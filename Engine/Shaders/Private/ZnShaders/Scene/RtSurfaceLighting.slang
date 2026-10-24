module "ZnShaders.Scene.RtSurfaceLighting";
// レイのヒット面の照明(正典)。プローブのベイク(ProbeBake)と RT 反射(Reflections)が同じ式でヒット面を照らす
// (Docs/Design/RayTracedReflectionsImplementationPlan.md D5 / DynamicGlobalIlluminationImplementationPlan.md D6)。
//
// 出射放射輝度(拡散だけ。1 バウンス近似):
//   albedo × ( 太陽・点光源・スポットライトの直接光(シャドウレイ。Lambert の 1/π 込み) + 間接光(プローブボリューム × その重み) )
//   プローブボリュームが無い / 重み 0 の場所の間接光は 0(無遮蔽の空 SH は足さない。屋内の面が空に照らされた扱いになるため)。
// 発光はマテリアルのヒット面を焼いた値(Docs/Design/RtSurfaceBake.md)を足す(焼いていなければ 0)。粗さ・金属度は読まない(拡散だけ)。
import ZnShaders.Shading.DeferredCommon; // LoadPointLight / LoadSpotLight / PointAttenuation / SpotConeAttenuation / SampleProbeVolumeAdaptive
import ZnShaders.Scene.MeshVertex;
import ZnShaders.Scene.RayTracing;
import ZnShaders.Core.Math; // PI

/** ヒット面の照明の入力(パスの定数から詰める)。index の無効値は kRtInvalidIndex。 */
public struct RtSurfaceLightingParams
{
    public RtShadeTable table;
    public float3 sunDirection;      // 太陽へ向かう方向(ワールド)。長さ 0 = 太陽無し
    public float3 sunIlluminance;    // 太陽イルミナンス(色 × 強度)
    public float sunShadowDistance;  // 太陽のシャドウレイの TMax
    public uint pointLightBufferIndex;
    public uint pointLightCount;     // 評価する件数(呼び出し側が上限で頭打ちにする)
    public uint spotLightBufferIndex;
    public uint spotLightCount;
    public uint probePoolIndex;      // プローブボリュームのプール(SRV)。無効 = 間接光 0
    public uint indexGridIndex;
    public uint indexGridOffset;
    public uint brickMetaIndex;
    public uint brickMetaOffset;
    public float3 gridOriginWs;
    public float cellSizeWs;
    public uint3 gridCount;
};

/** ヒット面(位置・レイ側へ向けた幾何法線・ベースカラー)。 */
public struct RtSurfaceHit
{
    public float3 position;
    public float3 normal;
    public float3 albedo;
    public float3 emissive; // 焼いた面の発光(シーンの放射輝度。焼いていなければ 0)
};

/**
* ヒット面を読む。worldToObject は法線変換用(row-vector 積 = 逆転置。非一様スケールでも正しい)。
* albedoLod = ベースカラーを読む mip(粗い mip でエイリアスとコストを抑える)。
*/
public RtSurfaceHit RtLoadSurfaceHit(RtShadeTable table, uint entryIndex, uint primitiveIndex, float2 barycentrics,
    float3 rayOrigin, float3 rayDir, float hitT, float3x3 worldToObject, SamplerState textureSampler, float albedoLod)
{
    const RtShadeEntry entry = LoadRtShadeEntry(table, entryIndex);
    ByteAddressBuffer vertices = entry.Vertices();
    ByteAddressBuffer indices = entry.Indices();

    // 三角形の 3 頂点(量子化 16B ストライド。デコードは Scene.MeshVertex)。
    const uint i0 = LoadMeshIndex(indices, entry.indexOffsetBytes, entry.indexIs16bit, primitiveIndex * 3 + 0);
    const uint i1 = LoadMeshIndex(indices, entry.indexOffsetBytes, entry.indexIs16bit, primitiveIndex * 3 + 1);
    const uint i2 = LoadMeshIndex(indices, entry.indexOffsetBytes, entry.indexIs16bit, primitiveIndex * 3 + 2);
    const MeshVertex v0 = LoadMeshVertex(vertices, entry.vertexOffsetBytes + i0 * kMeshVertexStrideBytes);
    const MeshVertex v1 = LoadMeshVertex(vertices, entry.vertexOffsetBytes + i1 * kMeshVertexStrideBytes);
    const MeshVertex v2 = LoadMeshVertex(vertices, entry.vertexOffsetBytes + i2 * kMeshVertexStrideBytes);

    const float bu = barycentrics.x;
    const float bv = barycentrics.y;
    const float2 uv = v0.uv * (1.0 - bu - bv) + v1.uv * bu + v2.uv * bv;

    // 幾何法線(オブジェクト空間)→ ワールドへ。法線は反変なので WorldToObject の row-vector 積(= 逆転置)で変換する。
    const float3 normalOS = cross(v1.position - v0.position, v2.position - v0.position);
    float3 n = mul(normalOS, worldToObject);
    const float normalLength = length(n);
    n = (normalLength > 1.0e-12) ? n / normalLength : float3(0.0, 1.0, 0.0);
    // 面をレイ側へ向ける(裏面ヒットは呼び出し側が扱うが、保険で両面扱い)。
    if (dot(n, rayDir) > 0.0)
    {
        n = -n;
    }

    RtSurfaceHit hit;
    hit.position = rayOrigin + rayDir * hitT;
    hit.normal = n;
    hit.albedo = RtEvaluateBaseColor(table, entry, primitiveIndex, barycentrics, uv, textureSampler, albedoLod);
    hit.emissive = RtEvaluateEmissive(entry, primitiveIndex, barycentrics, uv, textureSampler, albedoLod);
    return hit;
}

/** 点光源・スポットライトからの拡散の出射寄与(反射率を掛ける前。Lambert の 1/π 込み)。ライトごとにシャドウレイを 1 本撃つ。 */
float3 RtLocalLightsDiffuse(RaytracingAccelerationStructure tlas, RtSurfaceLightingParams params, float3 hitPos, float3 n,
    SamplerState textureSampler)
{
    float3 direct = 0.0;
    const float3 shadowOrigin = hitPos + n * 0.02;
    for (uint pointIndex = 0; pointIndex < params.pointLightCount; ++pointIndex)
    {
        const GpuPointLight light = LoadPointLight(params.pointLightBufferIndex, pointIndex);
        const float3 toLight = light.position - hitPos;
        const float dist = length(toLight);
        if (dist <= 1.0e-4)
        {
            continue;
        }
        const float3 l = toLight / dist;
        const float nDotL = dot(n, l);
        const float attenuation = PointAttenuation(dist, light.radius);
        if (nDotL <= 0.0 || attenuation <= 0.0)
        {
            continue;
        }
        RayDesc shadowRay;
        shadowRay.Origin = shadowOrigin;
        shadowRay.Direction = l;
        shadowRay.TMin = 0.0;
        shadowRay.TMax = max(dist - 0.04, 0.0);
        if (!RtTraceOcclusion(tlas, shadowRay, 0xFF, params.table, textureSampler))
        {
            direct += light.color * (light.intensity * attenuation * nDotL / PI);
        }
    }
    for (uint spotIndex = 0; spotIndex < params.spotLightCount; ++spotIndex)
    {
        const GpuSpotLight light = LoadSpotLight(params.spotLightBufferIndex, spotIndex);
        const float3 toLight = light.position - hitPos;
        const float dist = length(toLight);
        if (dist <= 1.0e-4)
        {
            continue;
        }
        const float3 l = toLight / dist;
        const float nDotL = dot(n, l);
        const float attenuation = PointAttenuation(dist, light.radius)
            * SpotConeAttenuation(light.direction, l, light.cosInner, light.cosOuter);
        if (nDotL <= 0.0 || attenuation <= 0.0)
        {
            continue;
        }
        RayDesc shadowRay;
        shadowRay.Origin = shadowOrigin;
        shadowRay.Direction = l;
        shadowRay.TMin = 0.0;
        shadowRay.TMax = max(dist - 0.04, 0.0);
        if (!RtTraceOcclusion(tlas, shadowRay, 0xFF, params.table, textureSampler))
        {
            direct += light.color * (light.intensity * attenuation * nDotL / PI);
        }
    }
    return direct;
}

/** ヒット面の拡散の出射放射輝度(冒頭の式)。 */
public float3 RtShadeSurfaceDiffuse(RaytracingAccelerationStructure tlas, RtSurfaceLightingParams params, RtSurfaceHit hit,
    SamplerState textureSampler)
{
    const float3 n = hit.normal;

    // 太陽直接光(シャドウレイ)。
    float3 direct = 0.0;
    const float sunLen = length(params.sunDirection);
    if (sunLen > 0.5)
    {
        const float3 sunDir = params.sunDirection / sunLen;
        const float nDotL = saturate(dot(n, sunDir));
        if (nDotL > 0.0)
        {
            RayDesc shadowRay;
            shadowRay.Origin = hit.position + n * 0.02;
            shadowRay.Direction = sunDir;
            shadowRay.TMin = 0.0;
            shadowRay.TMax = params.sunShadowDistance;
            if (!RtTraceOcclusion(tlas, shadowRay, 0xFF, params.table, textureSampler))
            {
                direct = params.sunIlluminance * (nDotL / PI);
            }
        }
    }

    // 点光源・スポットライトの直接光(シャドウレイ)。
    direct += RtLocalLightsDiffuse(tlas, params, hit.position, n, textureSampler);

    // 間接光 = プローブボリュームをヒット点で空間サンプル。無い / 重み 0 なら 0。
    // サンプル点はレイ側の法線方向へ、画面のライティングと同じ量(最小間隔 × 0.25 = セル寸 / 12。GiProbeVolume::NormalBiasWs)だけ
    // ずらす。面の上そのもの(バイアス 0)で引くと、厚さ 0 の面(両面の布)では反対側のプローブまでの距離が深度モーメントの平均と
    // 同じになり、Chebyshev が遮らない = 布の向こうの明るさがヒット面へ入り、多バウンスで布越しに漏れる。
    // viewDir は法線と同じ向きを渡す(ずらしが法線方向だけになる)。
    float3 indirect = 0.0;
    if (params.probePoolIndex != kRtInvalidIndex)
    {
        float volumeWeight;
        float volumeSkyVisibility;
        const float normalBiasWs = params.cellSizeWs / 12.0;
        const float3 volumeIndirect = SampleProbeVolumeAdaptive(
            params.indexGridIndex, params.indexGridOffset,
            params.brickMetaIndex, params.brickMetaOffset,
            params.probePoolIndex,
            params.gridOriginWs, params.cellSizeWs, params.gridCount,
            hit.position, n, n, normalBiasWs, volumeWeight, volumeSkyVisibility);
        indirect = volumeIndirect * volumeWeight;
    }

    return hit.albedo * (direct + indirect) + hit.emissive;
}
