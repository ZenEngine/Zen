// RT 反射のトレース(r.Reflections.Mode 3 = RT だけ。Docs/Design/RayTracedReflectionsImplementationPlan.md)。
//
// 1 画素 1 本(フル解像度)。反射レイの方向と pdf は SSR と同じ正典(ZnShaders.Shading.ReflectionRay)で作り、
// インライン RayQuery で TLAS を最近接トレースして、SSR と**同じ形のヒットレコード 2 枚**を書く:
//   {出射放射輝度, 信頼度} / {交点の world, pdf}(pdf 0 = 色なし)。
// resolve(近傍の D_local / pdf_neighbor の比推定)とテンポラル蓄積は SSR の CsSsrResolve / CsSsrTemporal をそのまま通す
// = Lighting が読む信号(プリフィルタ済み放射輝度 + 信頼度)は SSR と同じ契約。
//
// レイの結果:
//   表面ヒット : ヒット面の拡散の出射放射輝度(正典 ZnShaders.Scene.RtSurfaceLighting。太陽・ローカルライトの直接光 +
//                プローブボリュームの間接光)。信頼度 1。
//   距離上限まで何も無い : 空(SkyLight のソースキューブ)の放射輝度。交点は方向 × kSkyHitDistance の遠方点で表す
//                (resolve は交点から方向を復元するので、遠方点なら近傍の画素からもほぼ同じ方向になる)。信頼度 1。
//                空キューブが無ければ信頼度 0(下層のプローブ / スカイの IBL に任せる)。
//   面の下へ向かうサンプル・空 / 粗すぎる画素 : 空レコード(信頼度 0)。
// 仮の扱い(計画の D2 = 状態を持つ新しいレコードは、SSR の作り直し = モード 2 / 4 と同時に入れる): 空を遠方の交点で表す。
// ヒット面の粗さ・金属度・発光は読まない(拡散だけ。R1-1 でマテリアルの所在を広げてから)。
import ZnShaders.Core.Normal;   // OctDecode(G-Buffer 法線)
import ZnShaders.Core.Math;
import ZnShaders.Shading.ReflectionRay;
import ZnShaders.Scene.RayTracing;
import ZnShaders.Scene.RtSurfaceLighting;
import ZnShaders.Scene.ZenMaterial; // 静的サンプラの正典(gLinearClamp = s2 / gLinearWrap = s3)

// パス定数(b2)。C++ は生成ミラー(gReflectionsCB)を充填する。
struct ReflectionsConstants
{
    float4x4 invViewProj;     // clip → world(ジッタ入り = 深度バッファと整合する側)
    float3 cameraPos;
    uint frameIndex;          // 乱数の位相(SSR と同じ 64 周期)

    uint width;
    uint height;
    uint depthSrv;            // シーン深度(reverse-Z)
    uint normalSrv;           // G-Buffer 法線(RG16F oct)

    uint rmSrv;               // G-Buffer roughness/metallic
    uint intersectUav;        // ヒットレコード 1(RGBA16F: 出射放射輝度, 信頼度)
    uint hitWorldUav;         // ヒットレコード 2(RGBA32F: 交点の world, pdf)
    uint stochastic;          // 1 = VNDF / 0 = ミラー

    float maxRoughness;       // これより粗い画素はトレースしない(プローブ層へ)
    float maxDistance;        // レイの TMax(m)。届かなければ空
    float hitAlbedoLod;       // ヒット面のベースカラーを読む mip
    uint tlasIndex;

    uint shadeTableIndex;
    uint shadeTableOffset;
    uint materialParamsIndex; // 共有マテリアルパラメータ(無効 = ベースカラーは灰)
    uint skyCubeIndex;        // 空のソースキューブ(無効 = 空は信頼度 0)

    uint pointLightBufferIndex;
    uint pointLightCount;
    uint spotLightBufferIndex;
    uint spotLightCount;

    float3 sunDirection;      // 太陽へ向かう方向。ゼロ = 太陽無し
    uint probePoolIndex;      // プローブボリュームのプール(無効 = 間接光 0)

    float3 sunIlluminance;
    uint indexGridIndex;

    float3 gridOriginWs;
    float cellSizeWs;

    uint gridCountX;
    uint gridCountY;
    uint gridCountZ;
    uint indexGridOffset;

    uint brickMetaIndex;
    uint brickMetaOffset;
    uint pad0;
    uint pad1;
};
ConstantBuffer<ReflectionsConstants> gReflections : register(b2);

static const float kSkyHitDistance = 1.0e5;
// レコード 1(RGBA16F)へ書ける上限。half の最大有限値(65504)を超える有限値は格納で Inf になり、resolve / 履歴へ広がる。
static const float kMaxStoredRadiance = 60000.0;

RtShadeTable ReflectionsShadeTable()
{
    RtShadeTable table;
    table.srvIndex = gReflections.shadeTableIndex;
    table.offsetBytes = gReflections.shadeTableOffset;
    table.materialParamsSrv = gReflections.materialParamsIndex;
    return table;
}

RtSurfaceLightingParams ReflectionsLightingParams()
{
    RtSurfaceLightingParams params;
    params.table = ReflectionsShadeTable();
    params.sunDirection = gReflections.sunDirection;
    params.sunIlluminance = gReflections.sunIlluminance;
    params.sunShadowDistance = gReflections.maxDistance;
    params.pointLightBufferIndex = gReflections.pointLightBufferIndex;
    params.pointLightCount = gReflections.pointLightCount;
    params.spotLightBufferIndex = gReflections.spotLightBufferIndex;
    params.spotLightCount = gReflections.spotLightCount;
    params.probePoolIndex = gReflections.probePoolIndex;
    params.indexGridIndex = gReflections.indexGridIndex;
    params.indexGridOffset = gReflections.indexGridOffset;
    params.brickMetaIndex = gReflections.brickMetaIndex;
    params.brickMetaOffset = gReflections.brickMetaOffset;
    params.gridOriginWs = gReflections.gridOriginWs;
    params.cellSizeWs = gReflections.cellSizeWs;
    params.gridCount = uint3(gReflections.gridCountX, gReflections.gridCountY, gReflections.gridCountZ);
    return params;
}

[numthreads(8, 8, 1)]
[shader("compute")]
void CsRtReflectionsTrace(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    const int2 pixel = int2(dispatchThreadId.xy);
    if (any(dispatchThreadId.xy >= uint2(gReflections.width, gReflections.height)))
    {
        return;
    }
    RWTexture2D<float4> colorOut = (DescriptorHandle<RWTexture2D<float4>>)gReflections.intersectUav;
    RWTexture2D<float4> worldOut = (DescriptorHandle<RWTexture2D<float4>>)gReflections.hitWorldUav;

    Texture2D<float> depthTex = (DescriptorHandle<Texture2D<float>>)gReflections.depthSrv;
    Texture2D<float4> rmTex = (DescriptorHandle<Texture2D<float4>>)gReflections.rmSrv;
    const float depth = depthTex.Load(int3(pixel, 0));
    const float roughness = rmTex.Load(int3(pixel, 0)).x;
    if (depth <= 0.0 || roughness > gReflections.maxRoughness) // 空 or 粗すぎ(プローブ層に任せる)
    {
        colorOut[pixel] = float4(0.0, 0.0, 0.0, 0.0);
        worldOut[pixel] = float4(0.0, 0.0, 0.0, 0.0);
        return;
    }

    Texture2D<float2> normalTex = (DescriptorHandle<Texture2D<float2>>)gReflections.normalSrv;
    const float3 normal = OctDecode(normalTex.Load(int3(pixel, 0)).xy);
    const float2 uv = (float2(pixel) + 0.5) / float2(float(gReflections.width), float(gReflections.height));
    const float2 ndc = float2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);
    const float4 worldH = mul(gReflections.invViewProj, float4(ndc, depth, 1.0));
    const float3 worldPos = worldH.xyz / worldH.w;
    const float3 toCamera = gReflections.cameraPos - worldPos;
    const float viewDistance = length(toCamera);
    const float3 view = toCamera / max(viewDistance, 1.0e-6);

    float pdf;
    const float3 rayDir = SampleReflectionDirection(pixel, gReflections.frameIndex, gReflections.stochastic != 0,
        normal, view, roughness, pdf);
    if (dot(rayDir, normal) <= 1.0e-4) // 面の下へ向かうサンプルは棄却(SSR と同じ)
    {
        colorOut[pixel] = float4(0.0, 0.0, 0.0, 0.0);
        worldOut[pixel] = float4(0.0, 0.0, 0.0, 0.0);
        return;
    }
    // pdf は 0 を「色なし」に使うので正の値に保つ(SSR と同じ範囲)。
    const float storedPdf = clamp(pdf, 1.0e-4, 60000.0);

    // 自己交差の回避: 深度の再構成誤差は距離に比例するので、法線方向のずらしも距離に比例させる。
    const float originOffset = max(0.01, viewDistance * 0.001);
    RayDesc ray;
    ray.Origin = worldPos + normal * originOffset;
    ray.Direction = rayDir;
    ray.TMin = 0.0;
    ray.TMax = gReflections.maxDistance;

    DescriptorHandle<RaytracingAccelerationStructure> tlasHandle =
        (DescriptorHandle<RaytracingAccelerationStructure>)gReflections.tlasIndex;
    RaytracingAccelerationStructure tlas = tlasHandle;
    const RtShadeTable table = ReflectionsShadeTable();
    const RtHit hit = RtTraceClosest(tlas, ray, 0xFF, table, gLinearWrap);

    float3 radiance = float3(0.0, 0.0, 0.0);
    float confidence = 1.0;
    float3 hitWorld;
    if (hit.hit)
    {
        const RtSurfaceHit surface = RtLoadSurfaceHit(table, hit.instanceId + hit.geometryIndex, hit.primitiveIndex,
            hit.barycentrics, ray.Origin, rayDir, hit.t, (float3x3)hit.worldToObject, gLinearWrap,
            gReflections.hitAlbedoLod);
        radiance = RtShadeSurfaceDiffuse(tlas, ReflectionsLightingParams(), surface, gLinearWrap);
        hitWorld = surface.position;
    }
    else
    {
        hitWorld = worldPos + rayDir * kSkyHitDistance;
        if (gReflections.skyCubeIndex != kRtInvalidIndex)
        {
            DescriptorHandle<TextureCube<float4>> skyHandle = (DescriptorHandle<TextureCube<float4>>)gReflections.skyCubeIndex;
            TextureCube<float4> skyCube = skyHandle;
            radiance = skyCube.SampleLevel(gLinearClamp, rayDir, 0.0).rgb;
        }
        else
        {
            confidence = 0.0; // 空が無い = 下層(プローブ / スカイの IBL)に任せる
        }
    }

    // 非有限の放射輝度は使わない(反射 → 合成 → 次フレームの履歴へ広がるため。SSR と同じ)。
    if (any(isnan(radiance)) || any(isinf(radiance)))
    {
        colorOut[pixel] = float4(0.0, 0.0, 0.0, 0.0);
        worldOut[pixel] = float4(0.0, 0.0, 0.0, 0.0);
        return;
    }
    colorOut[pixel] = float4(min(radiance, kMaxStoredRadiance), confidence);
    worldOut[pixel] = float4(hitWorld, confidence > 0.0 ? storedPdf : 0.0);
}
