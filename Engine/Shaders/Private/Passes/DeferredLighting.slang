// Deferred のライティングパス。フルスクリーン三角形で G-Buffer + 深度を読み、ライトを累積して
// オフスクリーン color へ書く。深度からワールド座標を再構成する(invViewProj)。
// ポイントライトは useClusters=1 で froxel のライトリストのみ走査する(Clustered Deferred。
// リストは ClusteredLighting.slang の CsBuildClusters/CsCullLights が構築する)。0 で全ライトブルート。
import ZnShaders.Scene.PerView;
import ZnShaders.Core.FullscreenTriangle;
import ZnShaders.Shading.DeferredCommon;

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

    // スポットライト(GpuSpotLight 配列 SRV=64B)。ポイントと同型でクラスタ/ブルート走査する。
    uint spotLightBufferIndex;
    uint spotLightCount;
    uint pad2; // 16B 境界合わせ(C++ ミラーの sizeof 一致条件)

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

    // ---- Clustered Deferred(useClusters=1 でポイントライトを froxel リスト走査。0=全ライトブルート) ----
    uint useClusters;
    uint clusterLightCountIndex;    // per-cluster ライト件数 SRV(ByteAddressBuffer、uint/cluster)
    uint clusterLightIndicesIndex;  // per-cluster ライトインデックス SRV(uint、cluster*maxLightsPerCluster ストライド)
    uint maxLightsPerCluster;

    uint clusterGridX;
    uint clusterGridY;
    uint clusterGridZ;
    uint clusterTileSizePx;

    uint clusterScreenWidth;
    uint clusterScreenHeight;
    float clusterZNear;
    float clusterZFar;

    // ---- デバッグ ----
    uint shadowDebugCascades; // 1 でカスケードを色分けティント表示(r.Shadow.Visualize)
    uint debugPad0;           // 16B 境界合わせ(C++ ミラーの sizeof 一致条件)
    uint debugPad1;
    uint debugPad2;
};
ConstantBuffer<LightingPassConstants> gLightingConstants : register(b2);

// GlobalRootSignature の静的サンプラ s6 = 比較サンプラ(LessEqual・境界=白)。シャドウ PCF 用。
SamplerComparisonState gShadowCmpSampler : register(s6);

static const uint kInvalidResourceIndex = 0xFFFFFFFF;

// GlobalRootSignature の静的サンプラ s2 = LinearClamp(プリフィルタ済みキューブ / EnvBRDF LUT 用)。
SamplerState gIblLinearClampSampler : register(s2);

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

// 5×5 PCF の分離重み最適化(Castaño の optimized PCF)。一様 5×5 ボックスフィルタを
// バイリニア比較タップ 3×3=9 本の重み付き和に分解する(25 タップの総当たりと数学的に等価)。
// 各軸の重み uw0..2 の和は 12 なので正規化は 1/144。
float SampleShadowPcf(uint mapIndex, float2 uv, float receiverDepth)
{
    DescriptorHandle<Texture2D<float>> handle = (DescriptorHandle<Texture2D<float>>)mapIndex;
    Texture2D<float> shadowMap = handle;
    const float texelUv = gLightingConstants.shadowInvResolution;
    const float mapSize = 1.0 / texelUv;

    // テクセル空間へ。base = 最寄りのテクセル境界、s/t = その中の小数位置 [0,1)。
    const float2 texelPos = uv * mapSize;
    float2 baseUv = floor(texelPos + 0.5);
    const float s = texelPos.x + 0.5 - baseUv.x;
    const float t = texelPos.y + 0.5 - baseUv.y;
    baseUv = (baseUv - 0.5) * texelUv;

    const float uw0 = 4.0 - 3.0 * s;
    const float uw1 = 7.0;
    const float uw2 = 1.0 + 3.0 * s;
    const float u0 = (3.0 - 2.0 * s) / uw0 - 2.0;
    const float u1 = (3.0 + s) / uw1;
    const float u2 = s / uw2 + 2.0;

    const float vw0 = 4.0 - 3.0 * t;
    const float vw1 = 7.0;
    const float vw2 = 1.0 + 3.0 * t;
    const float v0 = (3.0 - 2.0 * t) / vw0 - 2.0;
    const float v1 = (3.0 + t) / vw1;
    const float v2 = t / vw2 + 2.0;

    float sum = 0.0;
    sum += uw0 * vw0 * shadowMap.SampleCmpLevelZero(gShadowCmpSampler, baseUv + float2(u0, v0) * texelUv, receiverDepth);
    sum += uw1 * vw0 * shadowMap.SampleCmpLevelZero(gShadowCmpSampler, baseUv + float2(u1, v0) * texelUv, receiverDepth);
    sum += uw2 * vw0 * shadowMap.SampleCmpLevelZero(gShadowCmpSampler, baseUv + float2(u2, v0) * texelUv, receiverDepth);
    sum += uw0 * vw1 * shadowMap.SampleCmpLevelZero(gShadowCmpSampler, baseUv + float2(u0, v1) * texelUv, receiverDepth);
    sum += uw1 * vw1 * shadowMap.SampleCmpLevelZero(gShadowCmpSampler, baseUv + float2(u1, v1) * texelUv, receiverDepth);
    sum += uw2 * vw1 * shadowMap.SampleCmpLevelZero(gShadowCmpSampler, baseUv + float2(u2, v1) * texelUv, receiverDepth);
    sum += uw0 * vw2 * shadowMap.SampleCmpLevelZero(gShadowCmpSampler, baseUv + float2(u0, v2) * texelUv, receiverDepth);
    sum += uw1 * vw2 * shadowMap.SampleCmpLevelZero(gShadowCmpSampler, baseUv + float2(u1, v2) * texelUv, receiverDepth);
    sum += uw2 * vw2 * shadowMap.SampleCmpLevelZero(gShadowCmpSampler, baseUv + float2(u2, v2) * texelUv, receiverDepth);
    return sum / 144.0;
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

// カスケード可視化(r.Shadow.Visualize): このピクセルを受け持つカスケードの index を返す(無し=0xFFFFFFFF)。
// 選択ロジックは ComputeSunShadow と同じカバレッジ方式(PCF は省く)。
uint FindShadowCascade(float3 worldPos, float3 N)
{
    const uint count = gLightingConstants.shadowCascadeCount;
    for (uint cascade = 0; cascade < count; ++cascade)
    {
        const float texelWorld = gLightingConstants.shadowTexelSizes[cascade];
        const float3 biased = worldPos + N * (texelWorld * gLightingConstants.shadowNormalBiasScale);
        const float4 clip = mul(GetShadowMatrix(cascade), float4(biased, 1.0));
        if (max(abs(clip.x), abs(clip.y)) < 1.0 && clip.z > 0.0 && clip.z < 1.0)
        {
            return cascade;
        }
    }
    return 0xFFFFFFFF;
}

// カスケードのティント色(0=赤 1=緑 2=青 3=黄)。
float3 CascadeTint(uint cascade)
{
    switch (cascade)
    {
    case 0: return float3(1.0, 0.2, 0.2);
    case 1: return float3(0.2, 1.0, 0.2);
    case 2: return float3(0.2, 0.4, 1.0);
    default: return float3(1.0, 1.0, 0.2);
    }
}

// ポイントライト1個ぶんの寄与(ブルート/クラスタ両経路で共有)。
float3 ShadePointLight(uint lightIndex, float3 N, float3 viewDir, float3 worldPos,
    float nDotV, float3 diffuseColor, float3 f0, float alpha)
{
    const GpuPointLight light = LoadPointLight(gLightingConstants.pointLightBufferIndex, lightIndex);
    const float3 toLight = light.position - worldPos;
    const float dist = length(toLight);
    const float3 lightDir = toLight / max(dist, 1e-4);
    const float attenuation = PointAttenuation(dist, light.radius);
    return EvaluateDirectBrdf(N, viewDir, lightDir, nDotV, diffuseColor, f0, alpha)
        * light.color * (light.intensity * attenuation);
}

// スポットライト1個ぶんの寄与(距離減衰 × 円錐減衰)。
float3 ShadeSpotLight(uint lightIndex, float3 N, float3 viewDir, float3 worldPos,
    float nDotV, float3 diffuseColor, float3 f0, float alpha)
{
    const GpuSpotLight light = LoadSpotLight(gLightingConstants.spotLightBufferIndex, lightIndex);
    const float3 toLight = light.position - worldPos;
    const float dist = length(toLight);
    const float3 lightDir = toLight / max(dist, 1e-4);
    const float attenuation = PointAttenuation(dist, light.radius)
        * SpotConeAttenuation(light.direction, lightDir, light.cosInner, light.cosOuter);
    if (attenuation <= 0.0)
    {
        return 0.0;
    }
    return EvaluateDirectBrdf(N, viewDir, lightDir, nDotV, diffuseColor, f0, alpha)
        * light.color * (light.intensity * attenuation);
}

// ピクセルが属する froxel の線形インデックスを返す(reverse-Z 無限遠 → 線形 view 距離 = near/depth)。
uint ComputeClusterIndex(int2 pixel, float depth)
{
    const float viewZ = gLightingConstants.clusterZNear / depth;
    const float logRatio = log2(gLightingConstants.clusterZFar / gLightingConstants.clusterZNear);
    const float zScale = float(gLightingConstants.clusterGridZ) / logRatio;
    const float zBias = -float(gLightingConstants.clusterGridZ) * log2(gLightingConstants.clusterZNear) / logRatio;
    uint slice = uint(max(log2(viewZ) * zScale + zBias, 0.0));
    slice = min(slice, gLightingConstants.clusterGridZ - 1);
    const uint tileX = min(uint(pixel.x) / gLightingConstants.clusterTileSizePx, gLightingConstants.clusterGridX - 1);
    const uint tileY = min(uint(pixel.y) / gLightingConstants.clusterTileSizePx, gLightingConstants.clusterGridY - 1);
    return tileX + gLightingConstants.clusterGridX * (tileY + gLightingConstants.clusterGridY * slice);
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

    // ---- 平行光源(太陽)。件数が少ないのでクラスタ化しない(従来どおり全件ブルート)。 ----
    // CSM は先頭ライト(=太陽)のみ。shadowCascadeCount==0 なら ComputeSunShadow が 1 を返し旧挙動。
    for (uint i = 0; i < gLightingConstants.directionalLightCount; ++i)
    {
        const GpuDirectionalLight light = LoadDirectionalLight(gLightingConstants.directionalLightBufferIndex, i);
        const float3 lightDir = normalize(-light.direction);
        const float shadow = (i == 0) ? ComputeSunShadow(worldPos, N) : 1.0;
        lit += EvaluateDirectBrdf(N, viewDir, lightDir, nDotV, diffuseColor, f0, alpha)
            * light.color * (light.intensity * shadow);
    }

    // ---- ローカルライト(ポイント+スポット)。useClusters=1 で froxel のライトリストのみ、0 で全ライトブルート。
    //      クラスタリストは bit31 で種別を区別する(立=スポット、無=ポイント)。 ----
    if (gLightingConstants.useClusters != 0)
    {
        const uint clusterIndex = ComputeClusterIndex(pixel, depth);
        DescriptorHandle<ByteAddressBuffer> cntHandle = (DescriptorHandle<ByteAddressBuffer>)gLightingConstants.clusterLightCountIndex;
        ByteAddressBuffer clusterCounts = cntHandle;
        DescriptorHandle<ByteAddressBuffer> idxHandle = (DescriptorHandle<ByteAddressBuffer>)gLightingConstants.clusterLightIndicesIndex;
        ByteAddressBuffer clusterIndices = idxHandle;

        const uint count = clusterCounts.Load(clusterIndex * 4);
        const uint listBase = clusterIndex * gLightingConstants.maxLightsPerCluster;
        for (uint k = 0; k < count; ++k)
        {
            const uint entry = clusterIndices.Load((listBase + k) * 4);
            if ((entry & 0x80000000u) != 0)
            {
                lit += ShadeSpotLight(entry & 0x7FFFFFFFu, N, viewDir, worldPos, nDotV, diffuseColor, f0, alpha);
            }
            else
            {
                lit += ShadePointLight(entry, N, viewDir, worldPos, nDotV, diffuseColor, f0, alpha);
            }
        }
    }
    else
    {
        for (uint j = 0; j < gLightingConstants.pointLightCount; ++j)
        {
            lit += ShadePointLight(j, N, viewDir, worldPos, nDotV, diffuseColor, f0, alpha);
        }
        for (uint s = 0; s < gLightingConstants.spotLightCount; ++s)
        {
            lit += ShadeSpotLight(s, N, viewDir, worldPos, nDotV, diffuseColor, f0, alpha);
        }
    }

    // ---- カスケード可視化(r.Shadow.Visualize): 受け持ちカスケードの色をティントする。 ----
    if (gLightingConstants.shadowDebugCascades != 0 && gLightingConstants.shadowCascadeCount != 0)
    {
        const uint cascade = FindShadowCascade(worldPos, N);
        if (cascade != 0xFFFFFFFF)
        {
            lit = lerp(lit, CascadeTint(cascade) * max(dot(lit, float3(0.299, 0.587, 0.114)), 0.05), 0.5);
        }
    }

    return float4(lit, 1.0);
}
