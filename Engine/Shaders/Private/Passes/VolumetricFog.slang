// **Volumetric Fog(froxel 型 統一ボリューメトリック)**(Docs/Design/VolumetricFog.md)。
// カメラ錐台に沿ったボクセル格子(幅/8 × 高さ/8 × 64 スライス、深度は指数分布)で近〜中距離の大気散乱を扱う。
//   CsFogInject    : froxel ごとの σt(消散)/σs(散乱)= 高さフォグ + 局所ボリューム(箱)+ 3D ノイズ
//   CsFogScatter   : 太陽(CSM + SDSM フィット + 雲影 + 大気透過率)× HG 位相、スカイ環境光、ローカルライト
//                    (クラスタリスト。影込み)を σs に掛けて in-scatter に。前フレームへ再投影して履歴と混合
//   CsFogIntegrate : 列ごとに前→後ろへ Frostbite 型のエネルギー保存積分(S = L(1−e^{−σt d})/σt、T *= e^{−σt d})
//   PsFogComposite : 不透明/スカイのピクセルへ color·T + accum(premultiplied ブレンド)
// ライティング資源は遅延/水面と同じ LightingPassConstants(ZnShaders.Shading.SceneLighting)を b2 のネストで受ける。
// 参照: Wronski SIGGRAPH 2014 / Hillaire (Frostbite) SIGGRAPH 2015 / Bauer (RDR2) SIGGRAPH 2019。
import ZnShaders.Scene.PerView;
import ZnShaders.Core.FullscreenTriangle;
import ZnShaders.Core.View;
import ZnShaders.Shading.DeferredCommon;
import ZnShaders.Shading.SceneLighting;
import ZnShaders.Core.Math; // HenyeyGreensteinPhase(正典)
import ZnShaders.Shading.VolumetricFogVolume; // 積分済みボリュームの読み方(合成・水・デバッグ表示で共有)

/** 局所フォグボリューム(箱。entity の OBB)。 */
struct FogVolumeGpu
{
    float4x4 worldToLocal; // ワールド → 箱ローカル(ローカルの [-half, +half] が箱)
    float3 albedo;
    float density;         // σt(1/m)
    float3 halfExtent;
    float falloff;         // 縁のフェード幅(m)
};

static const uint kFogMaxVolumes = 16;
static const uint kFogSlices = 64;

struct VolumetricFogConstants
{
    LightingPassConstants lighting; // 遅延ライティングと同じ(影 / 雲影 / クラスタ / ライトバッファ / 太陽透過率 / スカイ SH)

    uint gridX;            // froxel 格子(幅/8, 高さ/8)
    uint gridY;
    uint sliceCount;       // 64
    uint frameIndex;

    float fogNear;         // スライス 0 の視線距離(m)
    float fogFar;          // 最終スライスの視線距離(m)= maxDistance
    float cameraNear;      // reverse-Z 無限遠 透視の near(depth = near/viewZ)
    float invLogFarOverNear;

    float density;         // 大域 σt(1/m)
    float heightFalloff;   // 高さフォグの減衰(1/m)
    float baseHeight;      // 高さフォグの基準高度(ワールド Y)
    float anisotropy;      // HG の g

    float3 albedo;         // σs = σt · albedo
    float ambientScale;

    float sunScale;
    float temporalBlend;   // 履歴の重み(0.9)
    float jitterX;         // froxel 内オフセット [0,1)
    float jitterY;

    float jitterZ;
    float noiseScale;      // 3D ノイズの周波数(1/m)。0 = ノイズなし
    float noiseStrength;   // 密度の変調 [0,1]
    float windX;

    float windZ;
    float timeSeconds;
    float screenWidth;     // クラスタ索引用のピクセル座標復元
    float screenHeight;

    uint materialUav;      // CsFogInject が書く / CsFogScatter が読む(srv)
    uint materialSrv;
    uint scatterUav;       // CsFogScatter が書く
    uint historySrv;       // 前フレームの scatter(historyValid 時)

    uint scatterSrv;       // CsFogIntegrate が読む
    uint integratedUav;    // CsFogIntegrate が書く
    uint integratedSrv;    // PsFogComposite が読む
    uint depthSrv;         // 不透明深度(合成用)

    uint historyValid;
    uint debugView;        // 0 通常 / 1 透過率 / 2 in-scatter / 3 密度
    uint volumeCount;
    uint _pad0;

    FogVolumeGpu volumes[kFogMaxVolumes];
};
ConstantBuffer<VolumetricFogConstants> gFog : register(b2);

SamplerState gFogLinearClamp : register(s2); // LinearClamp(3D テクスチャ / 深度)
SamplerState gFogLinearWrap : register(s3);  // ノイズ

// ---- 深度分布(指数)。slice ∈ [0, N] ↔ viewZ ∈ [fogNear, fogFar] ----
float FogSliceToViewZ(float slice)
{
    return gFog.fogNear * exp(slice / float(gFog.sliceCount) * log(gFog.fogFar / gFog.fogNear));
}

float FogViewZToSlice(float viewZ)
{
    return float(gFog.sliceCount) * log(max(viewZ, gFog.fogNear) / gFog.fogNear) * gFog.invLogFarOverNear;
}

// froxel(xy, slice。小数オフセット込み)→ ワールド位置と視線距離。
float3 FogFroxelToWorld(float2 xy, float slice, out float viewZ)
{
    const float2 uv = xy / float2(gFog.gridX, gFog.gridY);
    viewZ = FogSliceToViewZ(slice);
    const float depth = gFog.cameraNear / viewZ; // 透視 無限遠 reverse-Z
    return WorldPositionFromUv(gViewParams.invViewProjUnjittered, uv, depth);
}

// 値ノイズ(3D。密度の揺らぎ用。決定的 hash)。
float FogHash(float3 p)
{
    p = frac(p * 0.3183099 + float3(0.1, 0.17, 0.29));
    p *= 17.0;
    return frac(p.x * p.y * p.z * (p.x + p.y + p.z));
}

float FogValueNoise(float3 p)
{
    const float3 i = floor(p);
    const float3 f = frac(p);
    const float3 u = f * f * (3.0 - 2.0 * f);
    return lerp(lerp(lerp(FogHash(i + float3(0, 0, 0)), FogHash(i + float3(1, 0, 0)), u.x),
                     lerp(FogHash(i + float3(0, 1, 0)), FogHash(i + float3(1, 1, 0)), u.x), u.y),
                lerp(lerp(FogHash(i + float3(0, 0, 1)), FogHash(i + float3(1, 0, 1)), u.x),
                     lerp(FogHash(i + float3(0, 1, 1)), FogHash(i + float3(1, 1, 1)), u.x), u.y), u.z);
}

// ---- 1. 注入: σt/σs ----
[numthreads(8, 8, 1)]
[shader("compute")]
void CsFogInject(uint3 dtid : SV_DispatchThreadID)
{
    if (dtid.x >= gFog.gridX || dtid.y >= gFog.gridY || dtid.z >= gFog.sliceCount)
    {
        return;
    }
    float viewZ;
    const float3 world = FogFroxelToWorld(float2(dtid.xy) + float2(gFog.jitterX, gFog.jitterY),
        float(dtid.z) + gFog.jitterZ, viewZ);

    // 高さフォグ(指数)。
    float sigmaT = gFog.density * exp(-gFog.heightFalloff * max(world.y - gFog.baseHeight, 0.0));
    float3 sigmaS = sigmaT * gFog.albedo;
    // 3D ノイズ(風で移流)で密度を揺らす。
    if (gFog.noiseScale > 0.0 && gFog.noiseStrength > 0.0)
    {
        const float3 p = (world - float3(gFog.windX, 0.0, gFog.windZ) * gFog.timeSeconds) * gFog.noiseScale;
        const float n = FogValueNoise(p) * 0.625 + FogValueNoise(p * 2.03) * 0.25 + FogValueNoise(p * 4.07) * 0.125;
        const float mod = lerp(1.0, saturate(n * 1.6 - 0.2), gFog.noiseStrength);
        sigmaT *= mod;
        sigmaS *= mod;
    }
    // 局所ボリューム(箱。縁でフェード)。
    for (uint v = 0; v < gFog.volumeCount; ++v)
    {
        const FogVolumeGpu box = gFog.volumes[v];
        const float3 local = mul(box.worldToLocal, float4(world, 1.0)).xyz;
        const float3 inside = box.halfExtent - abs(local);
        const float edge = min(inside.x, min(inside.y, inside.z));
        if (edge <= 0.0)
        {
            continue;
        }
        const float w = saturate(edge / max(box.falloff, 1e-3));
        sigmaT += box.density * w;
        sigmaS += box.density * w * box.albedo;
    }
    RWTexture3D<float4> material = (DescriptorHandle<RWTexture3D<float4>>)gFog.materialUav;
    material[dtid] = float4(sigmaS, sigmaT);
}

// ---- ライト評価ヘルパ(位相 × 減衰 × 影)----
float3 FogPointLight(LightingPassConstants c, uint lightIndex, float3 world, float3 V)
{
    const GpuPointLight light = LoadPointLight(c.pointLightBufferIndex, lightIndex);
    const float3 toLight = light.position - world;
    const float dist = length(toLight);
    const float attenuation = PointAttenuation(dist, light.radius);
    if (attenuation <= 0.0)
    {
        return 0.0;
    }
    const float3 L = toLight / max(dist, 1e-4);
    float thicknessUnused;
    const float shadow = ComputePointShadow(c, gFogLinearClamp, lightIndex, world, light.position, light.radius, thicknessUnused);
    return light.color * (light.intensity * attenuation * shadow * HenyeyGreensteinPhase(dot(V, L), gFog.anisotropy));
}

float3 FogSpotLight(LightingPassConstants c, uint lightIndex, float3 world, float3 V)
{
    const GpuSpotLight light = LoadSpotLight(c.spotLightBufferIndex, lightIndex);
    const float3 toLight = light.position - world;
    const float dist = length(toLight);
    const float3 L = toLight / max(dist, 1e-4);
    const float attenuation = PointAttenuation(dist, light.radius) * SpotConeAttenuation(light.direction, L, light.cosInner, light.cosOuter);
    if (attenuation <= 0.0)
    {
        return 0.0;
    }
    float thicknessUnused;
    const float shadow = ComputeSpotShadow(c, gFogLinearClamp, lightIndex, world, L, light.radius, thicknessUnused);
    return light.color * (light.intensity * attenuation * shadow * HenyeyGreensteinPhase(dot(V, L), gFog.anisotropy));
}

// ---- 2. 散乱 + 時間再投影 ----
[numthreads(8, 8, 1)]
[shader("compute")]
void CsFogScatter(uint3 dtid : SV_DispatchThreadID)
{
    if (dtid.x >= gFog.gridX || dtid.y >= gFog.gridY || dtid.z >= gFog.sliceCount)
    {
        return;
    }
    Texture3D<float4> material = (DescriptorHandle<Texture3D<float4>>)gFog.materialSrv;
    const float4 mat = material[dtid];
    const float3 sigmaS = mat.rgb;
    const float sigmaT = mat.a;

    float viewZ;
    const float3 world = FogFroxelToWorld(float2(dtid.xy) + float2(gFog.jitterX, gFog.jitterY),
        float(dtid.z) + gFog.jitterZ, viewZ);
    const float3 V = normalize(gViewParams.cameraWorldPos - world); // 観測方向(froxel → カメラ)
    const float2 pixel = (float2(dtid.xy) + 0.5) * float2(gFog.screenWidth, gFog.screenHeight) / float2(gFog.gridX, gFog.gridY);
    const LightingPassConstants c = gFog.lighting;

    float3 radiance = 0.0;
    if (any(sigmaS > 0.0))
    {
        // ---- 太陽 ----
        if (c.directionalLightBufferIndex != kInvalidResourceIndex && c.directionalLightCount > 0)
        {
            const GpuDirectionalLight sun = LoadDirectionalLight(c.directionalLightBufferIndex, 0);
            const float3 L = -normalize(sun.direction);
            float shadow = 1.0;
            if (c.shadowCascadeCount != 0)
            {
                float thicknessUnused;
                shadow = ComputeSunShadow(c, gFogLinearClamp, world, L, viewZ, pixel, thicknessUnused);
            }
            shadow *= SampleCloudShadow(c, gFogLinearClamp, world);
            const float phase = HenyeyGreensteinPhase(dot(V, L), gFog.anisotropy);
            radiance += sun.color * (sun.intensity * shadow * phase * gFog.sunScale) * c.sunTransmittance;
        }
        // ---- スカイ環境光(等方近似 = 上下半球の放射照度の平均)----
        if (c.skyIrradianceShIndex != kInvalidResourceIndex)
        {
            const float3 ambient = 0.5 * (EvaluateIrradianceSh(c.skyIrradianceShIndex, float3(0.0, 1.0, 0.0))
                + EvaluateIrradianceSh(c.skyIrradianceShIndex, float3(0.0, -1.0, 0.0)));
            radiance += ambient * gFog.ambientScale;
        }
        // ---- ローカルライト(クラスタリスト or ブルート。影込み)----
        if (c.useClusters != 0)
        {
            const float clusterDepth = c.clusterZNear / viewZ;
            const uint clusterIndex = ComputeClusterIndex(c, int2(pixel), clusterDepth);
            ByteAddressBuffer clusterCounts = (DescriptorHandle<ByteAddressBuffer>)c.clusterLightCountIndex;
            ByteAddressBuffer clusterIndices = (DescriptorHandle<ByteAddressBuffer>)c.clusterLightIndicesIndex;
            const uint count = clusterCounts.Load(clusterIndex * 4);
            const uint listBase = clusterIndex * c.maxLightsPerCluster;
            for (uint k = 0; k < count; ++k)
            {
                const uint entry = clusterIndices.Load((listBase + k) * 4);
                radiance += ((entry & 0x80000000u) != 0)
                    ? FogSpotLight(c, entry & 0x7FFFFFFFu, world, V)
                    : FogPointLight(c, entry, world, V);
            }
        }
        else
        {
            for (uint j = 0; j < c.pointLightCount; ++j)
            {
                radiance += FogPointLight(c, j, world, V);
            }
            for (uint s = 0; s < c.spotLightCount; ++s)
            {
                radiance += FogSpotLight(c, s, world, V);
            }
        }
    }
    float4 result = float4(sigmaS * radiance, sigmaT);

    // ---- 時間再投影(前フレームの froxel 空間で trilinear)----
    if (gFog.historyValid != 0)
    {
        const float4 prevClip = mul(gViewParams.prevViewProj, float4(world, 1.0));
        if (prevClip.w > 0.0)
        {
            const float2 prevUv = NdcToUv(prevClip.xy / prevClip.w);
            const float prevSlice = FogViewZToSlice(prevClip.w);
            if (all(prevUv >= 0.0) && all(prevUv <= 1.0) && prevSlice >= 0.0 && prevSlice <= float(gFog.sliceCount))
            {
                Texture3D<float4> history = (DescriptorHandle<Texture3D<float4>>)gFog.historySrv;
                const float4 prev = history.SampleLevel(gFogLinearClamp, float3(prevUv, prevSlice / float(gFog.sliceCount)), 0.0);
                result = lerp(result, prev, gFog.temporalBlend);
            }
        }
    }
    RWTexture3D<float4> scatter = (DescriptorHandle<RWTexture3D<float4>>)gFog.scatterUav;
    scatter[dtid] = result;
}

// ---- 3. 積分(列ごとに前→後ろ)----
[numthreads(8, 8, 1)]
[shader("compute")]
void CsFogIntegrate(uint3 dtid : SV_DispatchThreadID)
{
    if (dtid.x >= gFog.gridX || dtid.y >= gFog.gridY)
    {
        return;
    }
    Texture3D<float4> scatter = (DescriptorHandle<Texture3D<float4>>)gFog.scatterSrv;
    RWTexture3D<float4> integrated = (DescriptorHandle<RWTexture3D<float4>>)gFog.integratedUav;
    float3 accum = 0.0;
    float transmittance = 1.0;
    float zPrev = FogSliceToViewZ(0.0);
    for (uint s = 0; s < gFog.sliceCount; ++s)
    {
        const float zNext = FogSliceToViewZ(float(s + 1));
        const float d = zNext - zPrev;
        zPrev = zNext;
        const float4 v = scatter[uint3(dtid.xy, s)];
        const float sigmaT = max(v.a, 0.0);
        const float3 L = v.rgb;
        // 解析積分(Hillaire 2015): スライス内で σt/L 一定とみなし S = L·(1−e^{−σt d})/σt。
        const float att = exp(-sigmaT * d);
        const float3 S = sigmaT > 1e-5 ? L * (1.0 - att) / sigmaT : L * d;
        accum += transmittance * S;
        transmittance *= att;
        integrated[uint3(dtid.xy, s)] = float4(accum, transmittance);
    }
}

// ---- 4. 合成(フルスクリーン。premultiplied: rgb = accum、a = 1 − T)----
[shader("vertex")]
FullscreenVsOut VsFogComposite(uint id : SV_VertexID)
{
    return MakeFullscreenTriangleVertex(id);
}

[shader("pixel")]
float4 PsFogComposite(FullscreenVsOut input) : SV_Target0
{
    Texture2D<float> depthTex = (DescriptorHandle<Texture2D<float>>)gFog.depthSrv;
    Texture3D<float4> integrated = (DescriptorHandle<Texture3D<float4>>)gFog.integratedSrv;
    const float depth = depthTex.SampleLevel(gFogLinearClamp, input.uv, 0.0);
    // 空(depth 0)は最終スライス。それ以外は視線距離 → スライス座標。
    const float viewZ = depth > 0.0 ? gFog.cameraNear / depth : gFog.fogFar;
    // integrated[s] = 境界 s+1 までの累積 = 読む位置は半スライスずらす(VolumetricFogVolume)。
    const float4 fog = SampleIntegratedFog(integrated, gFogLinearClamp, input.uv, viewZ, gFog.fogFar);
    if (gFog.debugView == 1)
    {
        return float4(fog.aaa, 1.0);
    }
    if (gFog.debugView == 2)
    {
        return float4(fog.rgb, 1.0);
    }
    if (gFog.debugView == 3)
    {
        Texture3D<float4> material = (DescriptorHandle<Texture3D<float4>>)gFog.materialSrv;
        // 材質はスライスの中央の値(テクセル中心 = スライス座標 s + 0.5)= スライス座標のまま読む。
        const float w = clamp(FogViewZToSlice(viewZ), 0.0, float(gFog.sliceCount)) / float(gFog.sliceCount);
        const float4 m = material.SampleLevel(gFogLinearClamp, float3(input.uv, w), 0.0);
        return float4(saturate(m.aaa * 20.0), 1.0);
    }
    return float4(fog.rgb, 1.0 - fog.a);
}
