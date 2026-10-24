// 髪(ストランド)の頂点ごとの照明(Docs/Design/StrandHair.md §5.1 / §5.3)。エンジン専用。
//
// 1 スレッド = 1 ストランド。点ごとに位置・接線(隣の点から)・視線を求め、太陽・追加の平行光・ローカルライトを
// 遅延 / 半透明と**同じ部品**(SceneLighting の EvaluateDirectionalLight / VisitLocalLights = 向き・減衰・影)で回して、
// BRDF の所だけ髪の式(ZnShaders.Shading.Hair)に差し替える。結果は点ごとの色(float4。点バッファと同じ添字)へ書き、
// ラスタは線分に沿って補間するだけ。視線に依存する(ハイライト)のでビューごとに計算する。
//
// この版に無いもの: 多重散乱・環境光・フォグ・髪どうしの影(§6)・属性キャッシュ(色と粗さはグルームで 1 つ)・正射影ビュー。
import ZnShaders.Core.Math;
import ZnShaders.Scene.PerView;
import ZnShaders.Scene.ZenMaterial; // gLinearClamp(s2 の静的サンプラの正典)
import ZnShaders.Shading.HairShadow;  // HairSunOpticalDepth(自分のタイルの手前の本数)
import ZnShaders.Shading.HairScatter; // 密度ボリュームと Dual Scattering
import ZnShaders.Shading.DeferredCommon;
import ZnShaders.Shading.SceneLighting;
import ZnShaders.Shading.Hair;

static const uint kHairPointStride = 8;    // 量子化した点(HairProject.slang と同じ)
static const uint kHairStrandStride = 16;  // HairStrandGpu
static const uint kHairClusterStride = 24; // クラスタの境界箱
static const uint kHairColorStride = 16;   // 出力(float4)

struct HairStrandGpu
{
    uint pointOffset;
    uint segmentOffset;
    uint packed;         // bit0..7 = 点の数 / bit8..23 = クラスタ番号
    float random;
};

struct HairLightingConstants
{
    LightingPassConstants lighting; // 影・クラスタ・ライトのバッファ(半透明 / 粒の照明と同じ充填)

    float4x4 localToWorld;
    float4x4 worldToClip;

    float3 cameraWorldPos;
    uint strandCount;

    uint pointsSrv;      // raw: 量子化した点
    uint strandsSrv;     // raw: HairStrandGpu[]
    uint clustersSrv;    // raw: クラスタの境界箱
    uint colorsUav;      // RW raw: float4[](点ごとの出射放射輝度)

    float3 baseColor;    // 髪色(属性キャッシュが入るまではグルームで 1 つ)
    float roughness;

    float width;         // 画面の大きさ(カスケード境界のディザとクラスタの引き当てに使う画素位置)
    float height;
    float specularScale;
    uint instance;       // このインスタンスの番号(自分の影を髪の影から除く・自分のタイルの光学的厚みを引く)

    float4x4 worldToLocal;   // 密度ボリューム(ローカルの境界箱)へ
    float3 densityBoundsMin;
    float scatter;           // 多重散乱の強さ(0 = 単一散乱だけ)
    float3 densityBoundsMax;
    float selfShadowOpacity; // 影のタイルの「幅 1 テクセルの毛 1 本の不透明度」(Σα → 本数の換算)
    uint densitySrv;         // Texture3D<float>(無効 = 密度なし)
    uint _pad1;
    uint _pad2;
    uint _pad3;
};
ConstantBuffer<HairLightingConstants> gHairLighting : register(b2);

float3 LoadWorldPosition(uint pointIndex, float3 boundsMin, float3 boundsMax)
{
    ByteAddressBuffer points = (DescriptorHandle<ByteAddressBuffer>)gHairLighting.pointsSrv;
    const uint2 words = points.Load2(pointIndex * kHairPointStride);
    const float3 quantized = float3(float(words.x & 0xFFFFu), float(words.x >> 16), float(words.y & 0xFFFFu)) / 65535.0;
    return mul(gHairLighting.localToWorld, float4(lerp(boundsMin, boundsMax, quantized), 1.0)).xyz;
}

// ローカルライトを訪れて、髪の式で積む。
struct HairLocalLightVisitor : ILocalLightVisitor
{
    HairBsdfParams params;
    float3 tangent;
    float3 viewDir;
    float3 worldPos;
    HairDensityVolume volume;
    float scatter;
    float opacity;
    float3 sum;

    [mutating] void Visit(LocalLightSample light)
    {
        // 自己遮蔽と多重散乱の入力: 光へ向けて密度を辿った手前の本数。
        const float n = scatter > 0.0 ? HairDensityOpticalDepth(volume, gLinearClamp, worldPos, light.lightDir, 32) * opacity : 0.0;
        sum += HairDualScattering(params, tangent, light.lightDir, viewDir, n, scatter) * (light.unshadowed * light.shadow);
    }
};

float3 ShadeHairPoint(float3 worldPos, float3 tangent)
{
    const float3 viewDir = normalize(gHairLighting.cameraWorldPos - worldPos);
    HairBsdfParams params = MakeHairBsdfParams(gHairLighting.baseColor, gHairLighting.roughness);
    params.specularScale = gHairLighting.specularScale;

    // 影の法線オフセットの向き: 視点側を向く、接線に垂直な向き(繊維に「面の法線」は無い)。
    const float3 towardView = viewDir - tangent * dot(tangent, viewDir);
    const float3 N = normalize(towardView + tangent * 1e-4);

    // 画面位置と視点距離(カスケードの選択・境界のディザ・クラスタの引き当て)。
    const float4 clip = mul(gHairLighting.worldToClip, float4(worldPos, 1.0));
    const float viewDistance = max(clip.w, 1e-4);
    const float2 ndc = clip.xy / viewDistance;
    const float2 pixel = float2(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5) * float2(gHairLighting.width, gHairLighting.height);
    const bool onScreen = clip.w > 0.0 && all(abs(ndc) <= 1.0);
    const float2 clampedPixel = clamp(pixel, float2(0.0, 0.0), float2(gHairLighting.width - 1.0, gHairLighting.height - 1.0));

    float3 color = float3(0.0, 0.0, 0.0);
    const float scatter = gHairLighting.scatter;
    const float opacity = max(gHairLighting.selfShadowOpacity, 1e-3);
    HairDensityVolume volume;
    volume.worldToLocal = gHairLighting.worldToLocal;
    volume.boundsMin = gHairLighting.densityBoundsMin;
    volume.boundsMax = gHairLighting.densityBoundsMax;
    volume.volumeSrv = gHairLighting.densitySrv;

    // ---- 平行光(先頭 = 太陽だけ CSM・雲影・大気透過率)。入射は遅延 / 半透明と共有。----
    for (uint i = 0; i < gHairLighting.lighting.directionalLightCount; ++i)
    {
        float3 lightDir;
        float3 shadowedRadiance;
        float3 unshadowedRadiance;
        float geomThicknessWs;
        float3 specDir;
        float specWiden;
        EvaluateDirectionalLight(gHairLighting.lighting, gLinearClamp, i, worldPos, N, viewDir, viewDistance, clampedPixel,
            lightDir, shadowedRadiance, unshadowedRadiance, geomThicknessWs, specDir, specWiden, 1u, gHairLighting.instance);
        // 多重散乱の入力 = 手前の毛の本数: 太陽は自分の層付きタイル(無ければ密度)、2 灯目以降は密度。
        float n = 0.0;
        if (scatter > 0.0)
        {
            bool found = false;
            if (i == 0u)
            {
                const LightingPassConstants c = gHairLighting.lighting;
                n = HairSunOpticalDepth(c.hairShadowTileCount, c.hairShadowTilesIndex, c.hairShadowTilesOffset, c.hairShadowDepthIndex,
                    c.hairShadowLayersIndex, gLinearClamp, worldPos, gHairLighting.instance, found) / opacity;
            }
            if (!found)
            {
                n = HairDensityOpticalDepth(volume, gLinearClamp, worldPos, lightDir, 32) * opacity;
            }
        }
        color += HairDualScattering(params, tangent, lightDir, viewDir, n, scatter) * shadowedRadiance;
    }

    // ---- ローカルライト(クラスタが使えるのは画面内の点だけ。画面外は全件走査)。----
    uint clusterIndex = 0xFFFFFFFFu;
    if (gHairLighting.lighting.useClusters != 0 && onScreen)
    {
        // ComputeClusterIndex は reverse-Z の深度(viewZ = clusterZNear / depth)を取る。
        clusterIndex = ComputeClusterIndex(gHairLighting.lighting, int2(clampedPixel), gHairLighting.lighting.clusterZNear / viewDistance);
    }
    HairLocalLightVisitor visitor;
    visitor.params = params;
    visitor.tangent = tangent;
    visitor.viewDir = viewDir;
    visitor.worldPos = worldPos;
    visitor.volume = volume;
    visitor.scatter = scatter;
    visitor.opacity = opacity;
    visitor.sum = float3(0.0, 0.0, 0.0);
    VisitLocalLights(gHairLighting.lighting, gLinearClamp, clusterIndex, worldPos, N, visitor);
    color += visitor.sum;

    // ---- 環境光(遅延・半透明と同じ拡散の基底 = GI ボリューム → 空 SH)。髪の中は上(空)へ向けて密度を辿った遮蔽で暗くする。
    //      髪色を拡散アルベドの代わりに使う(既知の近似)。----
    const LightingPassConstants ambientLighting = gHairLighting.lighting;
    if (scatter > 0.0 && (ambientLighting.skyIrradianceShIndex != kInvalidResourceIndex
        || ambientLighting.probeIndexGridIndex != kInvalidResourceIndex))
    {
        const float nUp = HairDensityOpticalDepth(volume, gLinearClamp, worldPos, float3(0.0, 1.0, 0.0), 32) * opacity;
        float skyVisibilityUnused;
        float giVolumeWeightUnused;
        const float3 irradiance = EvaluateAmbientDiffuseBase(ambientLighting, worldPos, N, viewDir,
            skyVisibilityUnused, giVolumeWeightUnused);
        color += irradiance * params.baseColor * exp(-nUp) * scatter;
    }
    return color;
}

[numthreads(64, 1, 1)]
[shader("compute")]
void CsHairLighting(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= gHairLighting.strandCount)
    {
        return;
    }
    ByteAddressBuffer strands = (DescriptorHandle<ByteAddressBuffer>)gHairLighting.strandsSrv;
    ByteAddressBuffer clusters = (DescriptorHandle<ByteAddressBuffer>)gHairLighting.clustersSrv;
    RWByteAddressBuffer colors = (DescriptorHandle<RWByteAddressBuffer>)gHairLighting.colorsUav;

    const HairStrandGpu strand = strands.Load<HairStrandGpu>(id.x * kHairStrandStride);
    const uint pointCount = strand.packed & 0xFFu;
    const uint cluster = (strand.packed >> 8) & 0xFFFFu;
    const float3 boundsMin = clusters.Load<float3>(cluster * kHairClusterStride);
    const float3 boundsMax = clusters.Load<float3>(cluster * kHairClusterStride + 12);
    if (pointCount < 2)
    {
        return;
    }

    // 接線 = 隣の点から(内側の点は前後の点の差、端は片側の差)。根 → 先の向き。
    float3 previous = LoadWorldPosition(strand.pointOffset, boundsMin, boundsMax);
    float3 current = previous;
    float3 next = LoadWorldPosition(strand.pointOffset + 1, boundsMin, boundsMax);
    for (uint i = 0; i < pointCount; ++i)
    {
        const float3 difference = next - previous;
        const float3 tangent = difference * rsqrt(max(dot(difference, difference), 1e-16));
        const float3 color = ShadeHairPoint(current, tangent);
        colors.Store<float4>((strand.pointOffset + i) * kHairColorStride, float4(color, 1.0));
        previous = current;
        current = next;
        if (i + 2 < pointCount)
        {
            next = LoadWorldPosition(strand.pointOffset + i + 2, boundsMin, boundsMax);
        }
    }
}
