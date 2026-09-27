// forward の拡散照明(半透明メッシュ・エフェクトの粒。Docs/Design/EffectSystem.md §3-2 / TranslucencyPass.md)。
// 遅延ライティングと同じ資源(LightingPassConstants = 影 / 雲影 / クラスタ / ライトバッファ / 太陽透過率 / スカイ SH)から、
// 位置と法線の**拡散の放射照度**(albedo に掛ける値。1/π 込み)を返す。鏡面は持たない = 半透明と粒は拡散体として扱う。
// cbuffer は持たない(呼び側が b2 のネストから LightingPassConstants を渡す。サンプラも呼び側 = 同一レジスタの二重宣言を避ける)。
module "ZnShaders.Shading.ForwardLighting";
__exported import ZnShaders.Shading.SceneLighting; // LightingPassConstants を使う側へ再公開
import ZnShaders.Shading.DeferredCommon;

/** wrap 付き Lambert / π(厚みのある半透明が影側で真っ黒にならないよう少し回り込ませる)。 */
public float ForwardWrapLambert(float3 N, float3 L)
{
    const float wrap = 0.5;
    const float t = saturate((dot(N, L) + wrap) / ((1.0 + wrap) * (1.0 + wrap)));
    return t / 3.14159265;
}

float3 ForwardPointLightIrradiance(LightingPassConstants c, uint lightIndex, float3 worldPos, float3 N)
{
    const GpuPointLight light = LoadPointLight(c.pointLightBufferIndex, lightIndex);
    const float3 toLight = light.position - worldPos;
    const float dist = length(toLight);
    const float3 L = toLight / max(dist, 1e-4);
    return light.color * light.intensity * PointAttenuation(dist, light.radius) * ForwardWrapLambert(N, L);
}

float3 ForwardSpotLightIrradiance(LightingPassConstants c, uint lightIndex, float3 worldPos, float3 N)
{
    const GpuSpotLight light = LoadSpotLight(c.spotLightBufferIndex, lightIndex);
    const float3 toLight = light.position - worldPos;
    const float dist = length(toLight);
    const float3 L = toLight / max(dist, 1e-4);
    return light.color * light.intensity * PointAttenuation(dist, light.radius)
        * SpotConeAttenuation(light.direction, L, light.cosInner, light.cosOuter) * ForwardWrapLambert(N, L);
}

/**
* 拡散の放射照度: 太陽(CSM + 雲影)+ スカイ SH + ローカルライト(クラスタ。影なし)。
* deviceDepth / pixel = その点のスクリーン位置(カスケードの選択・ディザ・クラスタ索引に使う)。
* onScreen = pixel が画面内か(外ならクラスタを引かず全灯を回す = 粒ごとの照明で画面外の粒に使う)。
*/
public float3 ForwardDiffuseIrradiance(LightingPassConstants c, SamplerState linearClamp, float3 worldPos, float3 N,
    float deviceDepth, float2 pixel, bool onScreen)
{
    float3 irradiance = float3(0.0, 0.0, 0.0);
    if (c.skyIrradianceShIndex != kInvalidResourceIndex)
    {
        irradiance += EvaluateIrradianceSh(c.skyIrradianceShIndex, N); // cosine 畳み込み + 1/π 込み
    }
    if (c.directionalLightBufferIndex != kInvalidResourceIndex && c.directionalLightCount > 0u)
    {
        const GpuDirectionalLight sun = LoadDirectionalLight(c.directionalLightBufferIndex, 0u);
        const float3 L = -normalize(sun.direction);
        float shadow = 1.0;
        if (c.shadowCascadeCount != 0u && deviceDepth > 0.0)
        {
            float thicknessUnused;
            shadow = ComputeSunShadow(c, linearClamp, worldPos, N, ShadowViewDistance(c, deviceDepth), pixel, thicknessUnused);
        }
        shadow *= SampleCloudShadow(c, linearClamp, worldPos);
        irradiance += sun.color * sun.intensity * c.sunTransmittance * shadow * ForwardWrapLambert(N, L);
    }
    if (c.useClusters != 0u && onScreen && deviceDepth > 0.0)
    {
        const uint clusterIndex = ComputeClusterIndex(c, int2(pixel), deviceDepth);
        ByteAddressBuffer clusterCounts = (DescriptorHandle<ByteAddressBuffer>)c.clusterLightCountIndex;
        ByteAddressBuffer clusterIndices = (DescriptorHandle<ByteAddressBuffer>)c.clusterLightIndicesIndex;
        const uint count = clusterCounts.Load(clusterIndex * 4u);
        const uint listBase = clusterIndex * c.maxLightsPerCluster;
        for (uint k = 0u; k < count; ++k)
        {
            const uint entry = clusterIndices.Load((listBase + k) * 4u);
            irradiance += (entry & 0x80000000u) != 0u
                ? ForwardSpotLightIrradiance(c, entry & 0x7FFFFFFFu, worldPos, N)
                : ForwardPointLightIrradiance(c, entry, worldPos, N);
        }
    }
    else
    {
        for (uint j = 0u; j < c.pointLightCount; ++j)
        {
            irradiance += ForwardPointLightIrradiance(c, j, worldPos, N);
        }
        for (uint s = 0u; s < c.spotLightCount; ++s)
        {
            irradiance += ForwardSpotLightIrradiance(c, s, worldPos, N);
        }
    }
    return irradiance;
}
