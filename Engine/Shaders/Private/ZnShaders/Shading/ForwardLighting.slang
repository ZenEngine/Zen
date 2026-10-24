// forward の照明(半透明メッシュ・エフェクトの粒。Docs/Design/LitTranslucency.md / EffectSystem.md §3-2)。
// - ForwardSurfaceRadiance: 半透明メッシュ。遅延ライティングと**同じ共有部品**(SceneLighting の環境光・平行光・ローカルライト)で
//   不透明と同じ式の出射放射輝度を返す(鏡面・環境反射・ローカルライトの影込み)。
// - ForwardDiffuseIrradiance: エフェクトの粒。拡散の放射照度だけ(albedo に掛ける値。1/π 込み。粒は拡散体の近似)。
//   環境光は遅延と同じ EvaluateAmbientDiffuseBase(GI ボリューム → 空 SH)。
// cbuffer は持たない(呼び側が b2 のネストから LightingPassConstants を渡す。サンプラも呼び側 = 同一レジスタの二重宣言を避ける)。
module "ZnShaders.Shading.ForwardLighting";
__exported import ZnShaders.Shading.SceneLighting; // LightingPassConstants を使う側へ再公開
import ZnShaders.Shading.DeferredCommon;
import ZnShaders.Core.Math; // INV_PI(正典)

/** wrap 付き Lambert / π(厚みのある半透明が影側で真っ黒にならないよう少し回り込ませる)。 */
public float ForwardWrapLambert(float3 N, float3 L)
{
    const float wrap = 0.5;
    const float t = saturate((dot(N, L) + wrap) / ((1.0 + wrap) * (1.0 + wrap)));
    return t * INV_PI;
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
* 拡散の放射照度: 太陽(CSM + 雲影)+ 環境光(GI ボリューム → 空 SH)+ ローカルライト(クラスタ。影なし)。
* deviceDepth / pixel = その点のスクリーン位置(カスケードの選択・ディザ・クラスタ索引に使う)。
* onScreen = pixel が画面内か(外ならクラスタを引かず全灯を回す = 粒ごとの照明で画面外の粒に使う)。
*/
public float3 ForwardDiffuseIrradiance(LightingPassConstants c, SamplerState linearClamp, float3 worldPos, float3 N,
    float deviceDepth, float2 pixel, bool onScreen)
{
    // 環境光は遅延・半透明と同じ拡散の基底(cosine 畳み込み + 1/π 込み)。粒は面を持たないので、プローブを引く点の
    // バイアスは法線方向だけにする(視線の代わりに N を渡す。粒ごとの照明の N はカメラ向き)。
    float skyVisibilityUnused;
    float giVolumeWeightUnused;
    float3 irradiance = EvaluateAmbientDiffuseBase(c, worldPos, N, N, skyVisibilityUnused, giVolumeWeightUnused);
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

/** forward で照らす表面(G-Buffer に書くのと同じ量)。 */
public struct ForwardSurface
{
    public float3 worldPos;
    public float3 normal;     // 単位法線(法線マップ・両面の反転込み)
    public float3 viewDir;    // 表面 → カメラの単位ベクトル
    public float3 baseColor;
    public float metallic;
    public float roughness;   // 知覚粗さ(幾何スペキュラ AA 済み)
    public float ambientOcclusion; // マテリアル AO(環境光に掛ける。1 = 遮蔽なし)
};

/**
* 半透明メッシュの出射放射輝度(シーンカラーの空間)。遅延ライティングの既定シェーディングモデルと同じ部品・同じ順序
* (LitTranslucency.md §2.1。一致は RendererTests の AnalyticLightingTest が固定する):
* 環境光(GI / 空 SH + 空のプリフィルタ + 反射プローブ + split-sum。SSR なし)+ 平行光(太陽の CSM・雲影・大気透過)+
* ローカルライト(影あり・クラスタ or 全件)。deviceDepth / pixel = カスケード選択・ディザ・クラスタ索引用の画面位置。
*/
public float3 ForwardSurfaceRadiance(LightingPassConstants c, SamplerState linearClamp, ForwardSurface s, float deviceDepth, float2 pixel)
{
    // 粗さの下限(遅延と同じ 0.045 = alpha 0.002。点光源で TAA が拾う火花を防ぐ)。
    const float roughness = max(s.roughness, 0.045);
    const float alpha = roughness * roughness;
    const float3 N = s.normal;
    const float3 V = s.viewDir;
    const float nDotV = max(dot(N, V), 1e-4);
    const float3 diffuseColor = s.baseColor * (1.0 - s.metallic);
    const float3 f0 = lerp(float3(0.04, 0.04, 0.04), s.baseColor, s.metallic);
    const bool onScreen = deviceDepth > 0.0;
    const uint clusterIndex = (c.useClusters != 0u && onScreen) ? ComputeClusterIndex(c, int2(pixel), deviceDepth) : 0xFFFFFFFFu;

    const AmbientLighting ambient = EvaluateAmbientLighting(c, linearClamp, s.worldPos, N, V, nDotV, f0, roughness, clusterIndex,
        float4(0.0, 0.0, 0.0, 0.0));
    float3 lit = (diffuseColor * (ambient.irradiance * ambient.diffuseWeight) + ambient.specularIbl) * saturate(s.ambientOcclusion);

    float3 sssUnused = float3(0.0, 0.0, 0.0);
    const float shadowViewDepth = onScreen ? ShadowViewDistance(c, deviceDepth) : 0.0;
    const uint directionalCount = c.directionalLightBufferIndex != kInvalidResourceIndex ? c.directionalLightCount : 0u;
    for (uint i = 0u; i < directionalCount; ++i)
    {
        float3 lightDir;
        float3 shadowedRadiance;
        float3 unshadowedUnused;
        float thicknessUnused;
        float3 specDir;
        float specWiden;
        EvaluateDirectionalLight(c, linearClamp, i, s.worldPos, N, V, shadowViewDepth, pixel,
            lightDir, shadowedRadiance, unshadowedUnused, thicknessUnused, specDir, specWiden);
        lit += AccumulateDirectLight(N, V, lightDir, nDotV, diffuseColor, f0, alpha, alpha, 0.0, shadowedRadiance, sssUnused,
            specDir, specWiden, ambient.energyCompensation);
    }
    lit += AccumulateLocalLights(c, linearClamp, clusterIndex, N, V, s.worldPos, nDotV, diffuseColor, f0, alpha, alpha, 0.0,
        false, NoSkinLightParams(), 0.0, sssUnused, 0.0, float3(0.0, 0.0, 0.0), ambient.energyCompensation);
    return lit;
}
