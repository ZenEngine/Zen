// Deferred のライティングパス。フルスクリーン三角形で G-Buffer + 深度を読み、ライトを累積して
// オフスクリーン color へ書く。深度からワールド座標を再構成する(invViewProj)。
import PerView;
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
};
ConstantBuffer<LightingPassConstants> gLightingConstants : register(b2);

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

float3 OctDecode(float2 f)
{
    f = f * 2.0 - 1.0;
    float3 n = float3(f.x, f.y, 1.0 - abs(f.x) - abs(f.y));
    const float t = saturate(-n.z);
    n.x += n.x >= 0.0 ? -t : t;
    n.y += n.y >= 0.0 ? -t : t;
    return normalize(n);
}

struct VsOut
{
    float4 position : SV_Position;
    float2 uv : TEXCOORD0;
};

[shader("vertex")]
VsOut VsDeferredLighting(uint id : SV_VertexID)
{
    const float2 uv = float2((id << 1) & 2, id & 2);
    VsOut output;
    output.uv = uv;
    output.position = float4(uv * float2(2, -2) + float2(-1, 1), 0, 1);
    return output;
}

[shader("pixel")]
float4 PsDeferredLighting(VsOut input) : SV_Target0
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
    DescriptorHandle<Texture2D<uint>> ssaoHandle = (DescriptorHandle<Texture2D<uint>>)gLightingConstants.ssaoIndex;
    Texture2D<uint> ssaoTex = ssaoHandle;
    const float aoVisibility = saturate(float(ssaoTex.Load(int3(pixel, 0)).x) / 255.0);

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
