// Deferred のライティングパス。フルスクリーン三角形で G-Buffer + 深度を読み、ライトを累積して
// オフスクリーン color へ書く。深度からワールド座標を再構成する(invViewProj)。
import ZnShaders.Scene.PerView;
import ZnShaders.Core.FullscreenTriangle;
import ZnShaders.Shading.Brdf;

// パス定数(b2)。C++ は生成ミラー(DeferredLighting.*.g.h の gLightingConstantsCB)を充填して
// SetPassConstants で供給する。ライトは種別ごとの専用バッファ(PointLightFeature / DirectionalLightFeature 所有)。
struct LightingPassConstants
{
    // SceneTextures(スクリーンスペース入力のインデックス束)
    uint baseColorIndex;              // G-Buffer0 SRV(RGBA8 albedo)
    uint normalIndex;                 // G-Buffer1 SRV(RG16F oct 法線)
    uint rmIndex;                     // G-Buffer2 SRV(RG8 roughness/metallic)
    uint depthIndex;                  // 深度 SRV(R32_Float, reverse-Z)
    uint ssaoIndex;                   // XeGTAO AO term SRV(R8_Uint、可視率 × 255)

    // ライト
    uint directionalLightBufferIndex; // GpuDirectionalLight 配列の SRV(ByteAddressBuffer)
    uint directionalLightCount;
    uint pointLightBufferIndex;       // GpuPointLight 配列の SRV(ByteAddressBuffer)
    uint pointLightCount;

    // スカイライト(IBL。SkyLightFeature 所有の永続リソース。未キャプチャは invalid = 定数環境光へフォールバック)
    uint skyIrradianceShIndex;  // 放射照度 SH9(float4×9 raw バッファ。cosine 畳み込み+1/π 込み)
    uint prefilteredEnvIndex;   // GGX プリフィルタ済みキューブ(TextureCube、ミップ=roughness)
    uint envBrdfLutIndex;       // split-sum 第 2 項 LUT(RG16F、UV=(NoV, roughness))
    uint prefilteredMipCount;

    // 16B 境界合わせ(C++ ミラーの sizeof 一致条件)
    uint pad0;
    uint pad1;
    uint pad2;

    // ---- CSM(太陽=先頭 DirectionalLight のみ)。shadowCascadeCount==0 でシャドウ無効。 ----
    // 行列は world→シャドウ clip(ortho・標準 Z: 近=0)。カスケード選択はカバレッジ方式
    // (投影して |ndc|<1 の最初のカスケード)なのでビュー深度の split 配列は不要。
    float4x4 shadowMatrix0;
    float4x4 shadowMatrix1;
    float4x4 shadowMatrix2;
    float4x4 shadowMatrix3;
    float4 shadowTexelSizes;     // 各カスケードのワールドテクセルサイズ(法線オフセットバイアス用)
    uint shadowMapIndex0;        // 各カスケードの深度マップ SRV
    uint shadowMapIndex1;
    uint shadowMapIndex2;
    uint shadowMapIndex3;
    uint shadowCascadeCount;
    float shadowNormalBiasScale; // 法線オフセット = texelWorldSize × これ
    float shadowDistance;        // 以遠はシャドウをフェードアウト
    float shadowInvResolution;   // 1/解像度(PCF のテクセル UV)
};
ConstantBuffer<LightingPassConstants> gLightingConstants : register(b2);

// GlobalRootSignature の静的サンプラ s6 = 比較サンプラ(LessEqual・境界=白)。シャドウ PCF 用。
SamplerComparisonState gShadowCmpSampler : register(s6);

static const uint kInvalidResourceIndex = 0xFFFFFFFF;

// GlobalRootSignature の静的サンプラ s2 = LinearClamp(プリフィルタ済みキューブ / EnvBRDF LUT 用)。
SamplerState gIblLinearClampSampler : register(s2);

// 放射照度 SH9 の評価(SkyLightCapture.slang の ShBasis と同一基底)。
// 係数は cosine 畳み込みと 1/π を焼き込み済みなので、この和がそのまま diffuse 係数になる。
float3 EvaluateIrradianceSh(uint bufferIndex, float3 n)
{
    DescriptorHandle<ByteAddressBuffer> handle = (DescriptorHandle<ByteAddressBuffer>)bufferIndex;
    ByteAddressBuffer sh = handle;

    float y[9];
    y[0] = 0.282095;
    y[1] = 0.488603 * n.y;
    y[2] = 0.488603 * n.z;
    y[3] = 0.488603 * n.x;
    y[4] = 1.092548 * n.x * n.y;
    y[5] = 1.092548 * n.y * n.z;
    y[6] = 0.315392 * (3.0 * n.z * n.z - 1.0);
    y[7] = 1.092548 * n.x * n.z;
    y[8] = 0.546274 * (n.x * n.x - n.y * n.y);

    float3 irradiance = 0.0;
    for (uint i = 0; i < 9; ++i)
    {
        irradiance += asfloat(sh.Load4(i * 16).xyz) * y[i];
    }
    return max(irradiance, 0.0); // L2 近似のリンギングで負になり得る
}

// C++ ZnRenderer/GpuLight.h と一致(各 32B)。
struct GpuDirectionalLight
{
    float3 color;
    float intensity;
    float3 direction; // 進行方向
};

struct GpuPointLight
{
    float3 color;
    float intensity;
    float3 position;
    float radius; // 減衰半径
};

GpuDirectionalLight LoadDirectionalLight(uint bufferIndex, uint index)
{
    DescriptorHandle<ByteAddressBuffer> handle = (DescriptorHandle<ByteAddressBuffer>)bufferIndex;
    ByteAddressBuffer buffer = handle;
    const uint base = index * 32;
    GpuDirectionalLight l;
    l.color = asfloat(buffer.Load3(base));
    l.intensity = asfloat(buffer.Load(base + 12));
    l.direction = asfloat(buffer.Load3(base + 16));
    return l;
}

GpuPointLight LoadPointLight(uint bufferIndex, uint index)
{
    DescriptorHandle<ByteAddressBuffer> handle = (DescriptorHandle<ByteAddressBuffer>)bufferIndex;
    ByteAddressBuffer buffer = handle;
    const uint base = index * 32;
    GpuPointLight l;
    l.color = asfloat(buffer.Load3(base));
    l.intensity = asfloat(buffer.Load(base + 12));
    l.position = asfloat(buffer.Load3(base + 16));
    l.radius = asfloat(buffer.Load(base + 28));
    return l;
}

// 直接光の BRDF 評価(ZnShaders.Shading.Brdf: GGX スペキュラ + Lambert ディフューズ)。
// l は光源へ向かう正規化方向。返り値に光源の放射輝度(color × intensity × 減衰)を掛けて加算する。
float3 EvaluateDirectBrdf(float3 n, float3 v, float3 l, float nDotV, float3 diffuseColor, float3 f0, float alpha)
{
    const float nDotL = saturate(dot(n, l));
    if (nDotL <= 0.0)
    {
        return 0.0;
    }
    const float3 h = normalize(v + l);
    const float nDotH = saturate(dot(n, h));
    const float lDotH = saturate(dot(l, h));

    const float3 specular = SpecularD(alpha, nDotH) * SpecularV(alpha, nDotV, nDotL) * SpecularF(f0, lDotH);
    const float3 diffuse = diffuseColor * Diffuse();
    return (diffuse + specular) * nDotL;
}

// ===== CSM シャドウ評価 =====

float4x4 GetShadowMatrix(uint cascade)
{
    switch (cascade)
    {
    case 0: return gLightingConstants.shadowMatrix0;
    case 1: return gLightingConstants.shadowMatrix1;
    case 2: return gLightingConstants.shadowMatrix2;
    default: return gLightingConstants.shadowMatrix3;
    }
}

uint GetShadowMapIndex(uint cascade)
{
    switch (cascade)
    {
    case 0: return gLightingConstants.shadowMapIndex0;
    case 1: return gLightingConstants.shadowMapIndex1;
    case 2: return gLightingConstants.shadowMapIndex2;
    default: return gLightingConstants.shadowMapIndex3;
    }
}

// 5×5 PCF(ハードウェア比較フィルタ 25 タップ)。TODO: 分離重み 9 タップ最適化(数学的に等価)。
float SampleShadowPcf(uint mapIndex, float2 uv, float receiverDepth)
{
    DescriptorHandle<Texture2D<float>> handle = (DescriptorHandle<Texture2D<float>>)mapIndex;
    Texture2D<float> shadowMap = handle;
    const float texel = gLightingConstants.shadowInvResolution;
    float sum = 0.0;
    [unroll]
    for (int y = -2; y <= 2; ++y)
    {
        [unroll]
        for (int x = -2; x <= 2; ++x)
        {
            sum += shadowMap.SampleCmpLevelZero(gShadowCmpSampler, uv + float2(x, y) * texel, receiverDepth);
        }
    }
    return sum / 25.0;
}

// 指定カスケードでの遮蔽率(1=lit)。outCoverage = max(|ndc.xy|)(選択・ブレンド判定用)。
// 法線オフセットバイアス: 受光点をカスケードのテクセルサイズに比例して法線方向へ押し出し、
// 斜面のシャドウアクネを防ぐ(バイアスがテクセル密度へ自動追従)。
float SampleCascade(uint cascade, float3 worldPos, float3 N, out float coverage)
{
    const float texelWorld = gLightingConstants.shadowTexelSizes[cascade];
    const float3 biased = worldPos + N * (texelWorld * gLightingConstants.shadowNormalBiasScale);
    const float4 clip = mul(GetShadowMatrix(cascade), float4(biased, 1.0)); // ortho なので w=1
    coverage = max(abs(clip.x), abs(clip.y));
    if (coverage >= 1.0 || clip.z <= 0.0 || clip.z >= 1.0)
    {
        return 1.0; // このカスケードの範囲外
    }
    const float2 uv = clip.xy * float2(0.5, -0.5) + 0.5;
    return SampleShadowPcf(GetShadowMapIndex(cascade), uv, clip.z);
}

// 太陽シャドウ(1=lit, 0=全遮蔽)。カバレッジでカスケード選択し、縁 20% は次カスケードへブレンド。
// shadowDistance 付近では距離フェードして「シャドウが突然切れる」のを隠す。
float ComputeSunShadow(float3 worldPos, float3 N)
{
    const uint count = gLightingConstants.shadowCascadeCount;
    if (count == 0)
    {
        return 1.0;
    }
    const float dist = length(worldPos - gViewParams.cameraWorldPos);
    const float fadeRange = max(gLightingConstants.shadowDistance * 0.1, 1e-3);
    const float distanceFade = saturate((gLightingConstants.shadowDistance - dist) / fadeRange);
    if (distanceFade <= 0.0)
    {
        return 1.0;
    }

    for (uint cascade = 0; cascade < count; ++cascade)
    {
        float coverage;
        float shadow = SampleCascade(cascade, worldPos, N, coverage);
        if (coverage >= 1.0)
        {
            continue; // 次のカスケードへ
        }
        if (coverage > 0.8 && cascade + 1 < count)
        {
            float nextCoverage;
            const float nextShadow = SampleCascade(cascade + 1, worldPos, N, nextCoverage);
            if (nextCoverage < 1.0)
            {
                shadow = lerp(shadow, nextShadow, saturate((coverage - 0.8) / 0.2));
            }
        }
        return lerp(1.0, shadow, distanceFade);
    }
    return 1.0; // どのカスケードにも入らない(shadowDistance 外)
}

float3 OctDecode(float2 f)
{
    f = f * 2.0 - 1.0;
    float3 n = float3(f.x, f.y, 1.0 - abs(f.x) - abs(f.y));
    const float t = saturate(-n.z);
    n.x += n.x >= 0.0 ? -t : t;
    n.y += n.y >= 0.0 ? -t : t;
    return normalize(n);
}

[shader("vertex")]
FullscreenVsOut VsDeferredLighting(uint id : SV_VertexID)
{
    return MakeFullscreenTriangleVertex(id);
}

[shader("pixel")]
float4 PsDeferredLighting(FullscreenVsOut input) : SV_Target0
{
    const int2 pixel = int2(input.position.xy);

    DescriptorHandle<Texture2D<float4>> baseHandle = (DescriptorHandle<Texture2D<float4>>)gLightingConstants.baseColorIndex;
    DescriptorHandle<Texture2D<float4>> normalHandle = (DescriptorHandle<Texture2D<float4>>)gLightingConstants.normalIndex;
    DescriptorHandle<Texture2D<float4>> depthHandle = (DescriptorHandle<Texture2D<float4>>)gLightingConstants.depthIndex;
    Texture2D<float4> baseColorTex = baseHandle;
    Texture2D<float4> normalTex = normalHandle;
    Texture2D<float4> depthTex = depthHandle;

    const float depth = depthTex.Load(int3(pixel, 0)).x;
    const float3 baseColor = baseColorTex.Load(int3(pixel, 0)).rgb;

    // reverse-Z: 深度 0 = 遠平面 = ジオメトリ無し。背景はそのまま(クリア色)。
    if (depth <= 0.0)
    {
        return float4(baseColor, 1.0);
    }

    const float3 N = OctDecode(normalTex.Load(int3(pixel, 0)).xy);

    // 深度 + invViewProj でワールド座標を再構成する。
    const float2 ndc = input.uv * float2(2, -2) + float2(-1, 1);
    const float4 clip = float4(ndc, depth, 1.0);
    const float4 worldH = mul(gViewParams.invViewProj, clip);
    const float3 worldPos = worldH.xyz / worldH.w;

    // SSAO(XeGTAO)の可視率。環境光(間接光)にのみ乗算する(直接光は遮蔽計算済みのため対象外)。
    // ssaoIndex 無効(ReflectionProbe キャプチャ等の SSAO 省略パス)は遮蔽なし扱い。
    float aoVisibility = 1.0;
    if (gLightingConstants.ssaoIndex != kInvalidResourceIndex)
    {
        DescriptorHandle<Texture2D<uint>> ssaoHandle = (DescriptorHandle<Texture2D<uint>>)gLightingConstants.ssaoIndex;
        Texture2D<uint> ssaoTex = ssaoHandle;
        aoVisibility = saturate(float(ssaoTex.Load(int3(pixel, 0)).x) / 255.0);
    }

    // ---- 環境光(スカイライト IBL: SH diffuse + split-sum specular)。 ----
    DescriptorHandle<Texture2D<float4>> rmHandle = (DescriptorHandle<Texture2D<float4>>)gLightingConstants.rmIndex;
    Texture2D<float4> rmTex = rmHandle;
    const float2 rm = rmTex.Load(int3(pixel, 0)).xy;
    const float roughness = rm.x;
    const float metallic = rm.y;

    const float3 diffuseColor = baseColor * (1.0 - metallic);
    const float3 f0 = lerp(float3(0.04, 0.04, 0.04), baseColor, metallic);
    const float alpha = roughness * roughness;
    const float3 viewDir = normalize(gViewParams.cameraWorldPos - worldPos);
    const float nDotV = max(dot(N, viewDir), 1e-4);

    float3 ambient;
    if (gLightingConstants.skyIrradianceShIndex != kInvalidResourceIndex)
    {

        // ディフューズ: SH9 放射照度(cosine 畳み込み+1/π 込み)× ディフューズ色。
        const float3 diffuseIbl = diffuseColor * EvaluateIrradianceSh(gLightingConstants.skyIrradianceShIndex, N);

        // スペキュラ: プリフィルタ済みキューブ(ミップ=roughness)× EnvBRDF LUT(split-sum)。
        DescriptorHandle<TextureCube<float4>> envHandle = (DescriptorHandle<TextureCube<float4>>)gLightingConstants.prefilteredEnvIndex;
        TextureCube<float4> prefilteredEnv = envHandle;
        DescriptorHandle<Texture2D<float2>> lutHandle = (DescriptorHandle<Texture2D<float2>>)gLightingConstants.envBrdfLutIndex;
        Texture2D<float2> envBrdfLut = lutHandle;

        const float3 r = reflect(-viewDir, N);
        const float mip = roughness * float(gLightingConstants.prefilteredMipCount - 1);
        const float3 prefiltered = prefilteredEnv.SampleLevel(gIblLinearClampSampler, r, mip).rgb;
        const float2 envBrdf = envBrdfLut.SampleLevel(gIblLinearClampSampler, float2(nDotV, roughness), 0);
        const float3 specularIbl = prefiltered * (f0 * envBrdf.x + envBrdf.y);

        // AO はディフューズ/スペキュラ両方へ乗算(スペキュラ遮蔽の高品質化=SO 項は将来)。
        ambient = (diffuseIbl + specularIbl) * aoVisibility;
    }
    else
    {
        // スカイライト未キャプチャ時のフォールバック(従来の定数環境光)。
        ambient = baseColor * (0.03 * aoVisibility);
    }

    float3 lit = ambient;

    for (uint i = 0; i < gLightingConstants.directionalLightCount; ++i)
    {
        const GpuDirectionalLight light = LoadDirectionalLight(gLightingConstants.directionalLightBufferIndex, i);
        const float3 lightDir = normalize(-light.direction);
        lit += EvaluateDirectBrdf(N, viewDir, lightDir, nDotV, diffuseColor, f0, alpha) * light.color * light.intensity;
    }

    for (uint j = 0; j < gLightingConstants.pointLightCount; ++j)
    {
        const GpuPointLight light = LoadPointLight(gLightingConstants.pointLightBufferIndex, j);
        const float3 toLight = light.position - worldPos;
        const float dist = length(toLight);
        const float3 lightDir = toLight / max(dist, 1e-4);
        const float falloff = saturate(1.0 - dist / max(light.radius, 1e-4));
        const float attenuation = falloff * falloff;
        lit += EvaluateDirectBrdf(N, viewDir, lightDir, nDotV, diffuseColor, f0, alpha) * light.color * (light.intensity * attenuation);
    }

    return float4(lit, 1.0);
}
