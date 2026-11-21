import ZnShaders.VolumetricClouds.CloudMath;
// ボリューメトリック雲 "Skies" の描画パス(Nubis Evolved 2022 準拠。Nubis³ 2023 のサンプラ改良込み)。
// フルスクリーン三角形で深度を読み、雲層(球殻)をレイマーチして float4(輝度, 1-透過率) を出力する。
//
// レイマーチ(2022 p38-41):
//   step = near_step(3m) + far_offset(60m) × dist / 16384m(成長は制限)。各ステップで dimensional profile > 0 の
//   安価テストのみ、非ゼロなら noise 込みのフルサンプル。不透明で終了。フルサンプルごとに太陽方向を
//   256m / 10 サンプル(間隔は距離で拡大)で noise 込みマーチ。
// ライティング(2022 p42-61):
//   Light Energy = Direct + Ambient
//   Direct  = Transmittance × Phase_primary + ms_volume × Phase_secondary
//   ms_volume = Remap(dp × step, 0.1, 1, 0, 1) × pow(coverage × type, 0.25) × pow(attenuated, DepthPower) × pow(h, HeightPower)
//   Ambient = pow(1 - dp, 0.5) [2023 p144: × exp(-summed_ambient_density)]
//   HG g = 0.2、銀縁は複数 HG の art 合成(p49)。積分(p61): absorption += d(1-a); intensity += E d (1-a)。
// 2.5D cirrus(2022 p62-68): 2048m 上端で 1 サンプル、3 パターンのテクスチャを type で選び coverage で pow 侵食、
//   太陽方向 4 サンプルで同じライティング、3D 層の最後のサンプルとして統合。
// 出力: 不透明度加重の平均距離で大気(AP LUT)を引く(2022 p187)。
import ZnShaders.Core.FullscreenTriangle;
import ZnShaders.Scene.PerView;
import ZnShaders.Shading.DeferredCommon;
import ZnShaders.SkyAtmosphere.Common;
import ZnShaders.VolumetricClouds.Common;
import ZnShaders.Core.Math;     // PI / Remap / HenyeyGreensteinPhase(正典)
import ZnShaders.Core.Sampling; // InterleavedGradientNoise(正典)

struct CloudRayMarchingPassConstants
{
    VolumetricCloudsConstants clouds;

    // 雲影マップ(CsCloudShadowMap 専用)。
    float3 shadowCenterKm;
    uint shadowUavIndex;
    float3 shadowAxisU;
    float shadowExtentKm;
    float3 shadowAxisV;
    uint shadowResolution;

    // 太陽密度グリッド書き込み(CsCloudSunDensityGrid 専用。読み側とは別バッファ = ダブルバッファ)。
    float3 sunGridWriteOriginKm;
    uint sunGridUavIndex;
    float sunGridWriteExtentKm;
    uint sunGridSliceBegin;
    uint sunGridResolutionXY;
    uint sunGridResolutionZ;
};
ConstantBuffer<CloudRayMarchingPassConstants> gCloudRayMarchingConstants : register(b2);

struct CloudTextures
{
    Texture3D<float4> noiseTex;
    Texture2D<float4> ndfA;
    Texture2D<float4> ndfB;
    Texture2D<float4> vpLut;
    Texture2D<float4> cirrusTex;
};

CloudTextures LoadCloudTextures(VolumetricCloudsConstants c)
{
    CloudTextures t;
    t.noiseTex = (DescriptorHandle<Texture3D<float4>>)c.baseNoiseIndex;
    t.ndfA = (DescriptorHandle<Texture2D<float4>>)c.ndfAIndex;
    t.ndfB = (DescriptorHandle<Texture2D<float4>>)c.ndfBIndex;
    t.vpLut = (DescriptorHandle<Texture2D<float4>>)c.vpLutIndex;
    t.cirrusTex = (DescriptorHandle<Texture2D<float4>>)c.cirrusTexIndex;
    return t;
}

// dimensional profile のみ(安価な空領域判定)。
CloudSample ProfileAt(VolumetricCloudsConstants c, CloudTextures t, float3 posKm)
{
    return SampleCloudProfile(c, t.ndfA, t.ndfB, t.vpLut, posKm);
}

CloudSample ProfileAtLod(VolumetricCloudsConstants c, CloudTextures t, float3 posKm, float ndfLod)
{
    return SampleCloudProfile(c, t.ndfA, t.ndfB, t.vpLut, posKm, ndfLod);
}

float DensityAt(VolumetricCloudsConstants c, CloudTextures t, float3 posKm, float distanceKm, out CloudSample s)
{
    s = ProfileAt(c, t, posKm);
    if (s.dimensionalProfile <= kDimensionalProfileThreshold)
    {
        return 0.0;
    }
    return SampleCloudDensity(c, t.noiseTex, s, posKm, distanceKm);
}

float DensityAtLod(VolumetricCloudsConstants c, CloudTextures t, float3 posKm, float distanceKm, float mipBias, out CloudSample s)
{
    s = ProfileAt(c, t, posKm);
    if (s.dimensionalProfile <= kDimensionalProfileThreshold)
    {
        return 0.0;
    }
    return SampleCloudDensity(c, t.noiseTex, s, posKm, distanceKm, mipBias);
}

// 太陽/天頂方向の密度和グリッド(2023 p123-124)。範囲外/未完成なら false(明示サンプルへ)。
bool SampleSunGrid(VolumetricCloudsConstants c, float3 posKm, out float2 summed)
{
    summed = float2(0.0, 0.0);
    if (c.sunGridValid == 0u || c.sunGridIndex == 0xFFFFFFFF)
    {
        return false;
    }
    const float2 xy = (posKm.xy - c.sunGridOriginKm.xy) / max(c.sunGridExtentKm, 0.001) + 0.5;
    if (any(xy < 0.02) || any(xy > 0.98))
    {
        return false; // 縁は明示サンプルで(クランプ外挿を避ける)
    }
    const float z = CloudGridAltitudeUv(posKm, c.bottomRadiusKm, c.sunGridMinZKm, c.sunGridMaxZKm);
    if (z < 0.0 || z > 1.0) { return false; }
    Texture3D<float4> grid = (DescriptorHandle<Texture3D<float4>>)c.sunGridIndex;
    summed = grid.SampleLevel(gSkyLinearClampSampler, float3(xy, z), 0.0).rg;
    return true;
}

// LOD は **経路上の位置**(区間に対する割合)の関数。サンプル番号にすると、点数を変えたときに読む
// ノイズの mip まで変わり、密度場そのものが別物になる = 点数を減らした軽量版も、点数を増やした
// 収束参照も成立しなくなる。端の値は従来(太陽 24 点で 4.45 / 天頂 4 点で 1.75)と一致させてある。
static const float kLightLodBase = 1.0;
static const float kLightLodSunSlope = 3.45;     // 1.0 + 0.15 × 23
static const float kLightLodAmbientSlope = 0.75; // 1.0 + 0.25 × 3

// 末尾積分の点数予算。斜光路(tExit)が長いほど増やす。cheap = 2015 p86 の軽量ライトマーチ(alpha > 0.3)。
// **点数は品質ノブでしかない**: 区間は等比重みの正規化で、LOD は経路割合で決まるので点数に依存しない。
// 軽量側の幅(4〜12 / 天頂 2)は暫定値。alpha 0.3 でも透過率は 0.7 残るので、画質影響は実測で確認すること。
uint CloudLightTailSteps(float tExitKm, bool ambient, bool cheap)
{
    if (ambient) { return cheap ? 2u : 4u; }
    return cheap ? uint(clamp(ceil(tExitKm), 4.0, 12.0)) : uint(clamp(ceil(tExitKm), 8.0, 24.0));
}

// グリッド生成と範囲外フォールバックで同じ光学的深さを積分する。
// 積分区間・LOD・距離上限を共有し、カメラ距離で照明の定義を変えない。点数だけが品質ノブ。
// 等比(1.25)の重みは合計が tExit になるよう正規化するので、点数を変えても区間は保たれる。
float IntegrateCloudLight(VolumetricCloudsConstants c, CloudTextures tex, float3 posKm, bool ambient, bool cheap,
    uint stepsOverride)
{
    const float3 direction = ambient ? normalize(posKm) : c.sunDirection;
    const float tTop = RaySphere(posKm, direction, c.bottomRadiusKm + c.layerMaxKm).y;
    const float tBottom = RaySphere(posKm, direction, c.bottomRadiusKm + c.layerMinKm).x;
    const float tExit = clamp(tBottom > 0.0 ? min(tTop, tBottom) : tTop, 0.0, 130.0);
    const uint n = stepsOverride > 0u ? stepsOverride : CloudLightTailSteps(tExit, ambient, cheap);
    const float growth = ambient ? 1.0 : 1.25;
    const float lodSlope = ambient ? kLightLodAmbientSlope : kLightLodSunSlope;
    float total = 0.0;
    float weight = 1.0;
    for (uint i = 0u; i < n; ++i) { total += weight; weight *= growth; }
    float stepKm = tExit / total;
    float tKm = 0.0;
    float od = 0.0;
    for (uint i = 0u; i < n; ++i)
    {
        CloudSample sample;
        const float midKm = tKm + 0.5 * stepKm;
        const float3 p = posKm + direction * midKm;
        const float lod = kLightLodBase + lodSlope * saturate(midKm / max(tExit, 1.0e-4));
        od += DensityAtLod(c, tex, p, 4.0, lod, sample) * c.extinction * stepKm;
        tKm += stepKm;
        stepKm *= growth;
    }
    return od;
}



float CloudGridBlendWeight(VolumetricCloudsConstants c, float3 posKm)
{
    const float2 xy = (posKm.xy - c.sunGridOriginKm.xy) / max(c.sunGridExtentKm, 0.001) + 0.5;
    return CloudGridEdgeWeight(xy);
}

float CloudLightTail(VolumetricCloudsConstants c, CloudTextures tex, float3 posKm, bool ambient, bool cheap)
{
    float2 grid;
    const bool valid = SampleSunGrid(c, posKm, grid);
    const float weight = valid ? CloudGridBlendWeight(c, posKm) : 0.0;
    const float cached = ambient ? grid.g : grid.r;
    if (weight >= 1.0) { return cached; }
    return lerp(IntegrateCloudLight(c, tex, posKm, ambient, cheap, 0u), cached, weight);
}

// 太陽方向の密度和(2022 p41: 256m / 10 サンプル、間隔は距離で拡大、noise 込み)。
// 2023 p123: 先頭 2 サンプルは明示(表面付近のディテール)、以降はグリッドの事前計算値(8 フレーム償却)。
// 2023 p95: サンプルごとに LOD(mip)を下げる = 遠いサンプルほど平均密度(コーン相当の平滑化)。
// 2015 p86: 画像 alpha が 0.3 を超えたら軽量版(サンプル数半分・LOD さらに粗く)。既に濃い雲の奥なので差は見えない。
float SumSunDensity(VolumetricCloudsConstants c, CloudTextures t, float3 posKm, float distanceKm, bool cheap)
{
    // 局所の明示サンプルは **lightMarchKm(256m)の全長** を覆う。その先(層の出口まで)は密度グリッド/明示の末尾積分。
    // 以前は「10 点で 256m」の等比列の先頭 2 点だけを明示にしていて、覆っていたのは 11m だった。残りを受け持つ
    // グリッドは 1 ボクセル ≈ 190m なので、房(数十〜200m)どうしの影が消え、雲底と芯がなだらかな灰色の面になる。
    // LOD はステップ長に合わせる(ステップより細かいノイズを点で読むと、細胞の影が点描になる)。
    // 点数は lightSampleCount(設定値)。軽量時(視線上の不透明度 > 0.3。2015 p86)は半分。
    const uint nFull = max(c.lightSampleCount, 1u);
    const uint n = cheap ? (nFull + 1u) / 2u : nFull; // 切り上げの半分(1 → 1、2 → 1、3 → 2、10 → 5)。軽量側が通常側を上回らない
    // 等比で広がる間隔: 合計が lightMarchKm になるよう正規化。
    const float growth = 1.35;
    float totalWeight = 0.0;
    float w = 1.0;
    for (uint i = 0u; i < n; ++i)
    {
        totalWeight += w;
        w *= growth;
    }
    float summed = 0.0;
    float tKm = 0.0;
    float stepKm = c.lightMarchKm / totalWeight;
    for (uint i = 0u; i < n; ++i)
    {
        const float3 samplePos = posKm + c.sunDirection * (tKm + stepKm * 0.5);
        const float lod = max(log2(stepKm / max(2.0 * c.noiseTexelKm, 1.0e-4)), 0.0) + (cheap ? 1.0 : 0.0);
        CloudSample s;
        const float d = DensityAtLod(c, t, samplePos, distanceKm + tKm, lod, s);
        summed += d * c.extinction * stepKm;
        tKm += stepKm;
        stepKm *= growth;
    }
    return summed + CloudLightTail(c, t, posKm + c.sunDirection * tKm, false, cheap);
}

// 天頂方向の光学的深さ。グリッド内外で同じ層上端まで積分する。
float SumAmbientDensity(VolumetricCloudsConstants c, CloudTextures t, float3 posKm, bool cheap)
{
    return CloudLightTail(c, t, posKm, true, cheap);
}

// 位相: 2 ローブ HG(前方 0.7 / 後方 -0.2 を lerp。Frostbite 2016 / three-geospatial と同型)。
// attenuation は多重散乱オクターブごとの g 減衰(高次ほど等方に近づく)。2022 の「主 HG(0.2)+銀縁の max」は
// ほぼ等方で順光と逆光の差が出ないため置き換えた(銀縁は前方ローブ 0.7 が自然に出す)。
float CloudPhase(VolumetricCloudsConstants c, float cosTheta, float attenuation)
{
    return lerp(HenyeyGreensteinPhase(cosTheta, c.phaseForwardG * attenuation),
        HenyeyGreensteinPhase(cosTheta, c.phaseBackwardG * attenuation), c.phaseLobeMix);
}

/** 1 サンプルのライトエネルギー(2022 p42-59 + 2023 p144)。 */
struct CloudLightEnergy
{
    float direct;
    float ambient;
};

CloudLightEnergy EvaluateLightEnergy(VolumetricCloudsConstants c, CloudTextures t, CloudSample s, float3 posKm,
    float distanceKm, float stepKm, float cosTheta, float phasePrimary, float phaseSecondary, bool cheapLight)
{
    const float absorptionScale = 1.0 + c.precipitation * c.rainAbsorption;
    const float summed = SumSunDensity(c, t, posKm, distanceKm, cheapLight) * absorptionScale;
    const float attenuatedLight = exp(-summed); // Beer-Lambert(p46)

    // 多重散乱オクターブ(Wrenninge / Frostbite 2016): Σ_k b^k × exp(-a^k × od) × phase(c^k)。k=0 は Beer-Lambert ×
    // 2 ローブ位相。正規化はしない(od=0 で総和 ≈ 2)。単散乱は実雲の明るさ(アルベド ≈ 1 の多重散乱)を大きく
    // 下回るので、この和がかつての lightEnergyScale=12 の art 倍率を物理側で置き換える。
    float scatteredLight = attenuatedLight * phasePrimary;
    {
        const uint octaves = clamp(c.msOctaves, 1u, 8u);
        float a = 1.0;
        float b = 1.0;
        float pa = 1.0;
        for (uint k = 1u; k < octaves; ++k)
        {
            a *= c.msAttenuation;
            b *= c.msContribution;
            pa *= c.msEccentricity;
            scatteredLight += b * exp(-summed * a) * CloudPhase(c, cosTheta, pa);
        }
    }

    // ms_volume(p54 verbatim。step は m 単位で書かれているので km × 1000)
    float msVolume = Remap(s.dimensionalProfile * (stepKm * 1000.0), 0.1, 1.0, 0.0, 1.0) * pow(max(s.coverage * s.type, 1.0e-4), 0.25);
    msVolume *= pow(max(attenuatedLight, 1.0e-4), c.msDepthPower);
    msVolume *= pow(max(s.heightFraction, 1.0e-4), c.msHeightPower);

    CloudLightEnergy e;
    e.direct = (scatteredLight + msVolume * phaseSecondary) * c.lightEnergyScale;
    // 2023 p144: pow(1-dp, 0.5) × exp(-summed_ambient_density)。資料の summed density は「密度」のスケール
    // (消散係数を掛けない)なので、本実装の光学的深さ(density × 85/km × 0.4km ≈ 17)をそのまま入れると
    // 雲底の環境光が 0 になり、太陽が真上でも底が真っ黒になる。ambientOcclusionScale で資料のスケールへ寄せる。
    e.ambient = pow(saturate(1.0 - s.dimensionalProfile), 0.5)
        * exp(-SumAmbientDensity(c, t, posKm, cheapLight) * c.ambientOcclusionScale);
    return e;
}

bool GetCloudLayerRange(VolumetricCloudsConstants c, float3 origin, float3 dir, float shellBottom, float shellTop,
    out float tStart, out float tEnd)
{
    const float height = length(origin);
    const float2 iBottom = RaySphere(origin, dir, shellBottom);
    const float2 iTop = RaySphere(origin, dir, shellTop);
    tStart = 0.0;
    tEnd = 0.0;
    if (height < shellBottom)
    {
        const float altitude = max(height - c.bottomRadiusKm, 0.0);
        const float cosHorizon = -sqrt(altitude * (2.0 * c.bottomRadiusKm + altitude)) / (c.bottomRadiusKm + altitude);
        const float upDot = dot(origin, dir) / max(height, 0.0001);
        if (upDot < cosHorizon)
        {
            return false;
        }
        tStart = iBottom.y;
        tEnd = iTop.y;
    }
    else if (height <= shellTop)
    {
        tStart = 0.0;
        tEnd = (iBottom.x > 0.0) ? iBottom.x : iTop.y;
    }
    else
    {
        if (iTop.x < 0.0)
        {
            return false;
        }
        tStart = iTop.x;
        tEnd = (iBottom.x > 0.0) ? iBottom.x : iTop.y;
    }
    tEnd = min(tEnd, tStart + c.maxMarchKm);
    return tEnd > tStart;
}

float4 SampleAerialPerspective(VolumetricCloudsConstants c, float2 uv, float depthKm)
{
    if (c.aerialPerspectiveLutIndex == 0xFFFFFFFF)
    {
        return float4(0.0, 0.0, 0.0, 0.0);
    }
    float slice = AerialPerspectiveDepthToSlice(depthKm);
    float weight = 1.0;
    if (slice < 0.5)
    {
        weight = saturate(slice * 2.0);
        slice = 0.5;
    }
    const float w = sqrt(slice / AP_SLICE_COUNT);
    Texture3D<float4> lut = (DescriptorHandle<Texture3D<float4>>)c.aerialPerspectiveLutIndex;
    return weight * lut.SampleLevel(gSkyLinearClampSampler, float3(uv, w), 0);
}

// 2.5D cirrus のライティング(2022 p67: 4 ライトサンプル、同じライティング式)。上下どちらの経路でも同一。
void CirrusLighting(VolumetricCloudsConstants c, CloudTextures t, float2 posXyKm, CloudNdf n, float cirrus,
    float phasePrimary, float phaseSecondary, out float direct, out float ambient);

// 2.5D cirrus 密度(2022 p65 verbatim)。
float CirrusDensity(VolumetricCloudsConstants c, CloudTextures t, float2 posXyKm, float cirrusCoverage, float cirrusType)
{
    const float2 uv = (posXyKm - c.windOffsetKm.xy * 1.5) / max(c.cirrusScaleKm, 0.001);
    const float3 cr = t.cirrusTex.SampleLevel(gCloudLinearWrapSampler, uv, 0.0).rgb; // streaky / wispy / round
    float density = Remap(cirrusType, 0.5, 1.0, Remap(cirrusType, 0.0, 0.5, cr.r, cr.g), cr.b);
    density = pow(max(density, 1.0e-4), 1.0 - Remap(cirrusCoverage, 0.0, 1.0, -0.9, 0.9));
    density *= Remap(pow(cirrusCoverage, 3.0), 0.0, 0.5, 0.0, 1.0);
    return saturate(density);
}

void CirrusLighting(VolumetricCloudsConstants c, CloudTextures t, float2 posXyKm, CloudNdf n, float cirrus,
    float phasePrimary, float phaseSecondary, out float direct, out float ambient)
{
    float summed = 0.0;
    [unroll]
    for (int li = 1; li <= 4; ++li)
    {
        const float2 offset = c.sunDirection.xy * (0.15 * float(li));
        summed += CirrusDensity(c, t, posXyKm + offset, n.cirrusCoverage, n.cirrusType) * 0.5;
    }
    const float attenuated = exp(-summed);
    direct = (attenuated * phasePrimary + 0.5 * cirrus * phaseSecondary) * c.lightEnergyScale;
    ambient = pow(1.0 - cirrus, 0.5);
}

[shader("vertex")]
FullscreenVsOut VsCloudRayMarching(uint id : SV_VertexID)
{
    return MakeFullscreenTriangleVertex(id);
}

struct CloudRayMarchOutput
{
    float4 scattering : SV_Target0;
    float distanceKm : SV_Target1;
};

[shader("pixel")]
CloudRayMarchOutput PsCloudRayMarching(FullscreenVsOut input)
{
    const VolumetricCloudsConstants c = gCloudRayMarchingConstants.clouds;

    const uint divisor = max(c.resolutionDivisor, 1u);
    const uint2 subPixel = CloudSubPixelOffset(c.subPixelIndex, divisor);
    const float2 pixPos = float2(uint2(input.position.xy) * divisor + subPixel) + 0.5;
    const float2 uv = pixPos / c.screenResolution;
    const float2 ndc = uv * float2(2.0, -2.0) + float2(-1.0, 1.0);

    const float3 origin = c.cameraPosKm;
    const float3 dir = normalize(CloudUnprojectClip(c, float3(ndc, kCloudRayDirectionDepth)) - origin);

    CloudRayMarchOutput result;
    result.scattering = float4(0.0, 0.0, 0.0, 0.0);
    // 雲が無いレイの代表距離は「無限遠」扱い(大きい値)にする。0 にすると再構成の再投影点がカメラ
    // 位置に退化して無効になり、非担当画素が隣の低解像度サンプル(地平線越しの雲)へフォールバック
    // して地平線の下が白くちらつく。
    result.distanceKm = 10000.0;

    // マーチ区間は stratus 層(NDF 高度範囲)のみ。cirrus は層外の 1 サンプルとして別途交差する
    // (区間に含めると空の区間へステップ予算を割いて層内が粗くなる)。
    const float shellBottom = c.bottomRadiusKm + c.layerMinKm;
    const float shellTop = c.bottomRadiusKm + c.layerMaxKm;
    float tStart;
    float tEnd;
    const bool hasLayer = GetCloudLayerRange(c, origin, dir, shellBottom, shellTop, tStart, tEnd);
    // 地平線より下(地面)を向くレイは層も cirrus も無い。
    {
        const float height = length(origin);
        const float altitude = max(height - c.bottomRadiusKm, 0.0);
        const float cosHorizon = -sqrt(altitude * (2.0 * c.bottomRadiusKm + altitude)) / (c.bottomRadiusKm + altitude);
        if (height < shellBottom && dot(origin, dir) / max(height, 0.0001) < cosHorizon)
        {
            return result;
        }
    }
    if (!hasLayer)
    {
        tStart = 0.0;
        tEnd = 0.0;
    }
    result.distanceKm = tStart;

    // 深度はサブピクセルではなく **ブロック(divisor×divisor)の最遠**(reverse-Z の最小、0 = 空)で見る。サブピクセルの
    // 深度で切ると、ブロックに空画素が残っていてもそのフレームの低解像度サンプルが「雲なし」になり、輪郭の再構成
    // (フォールバック bilinear / 分散クリップ / 収束混合)が空の値を混ぜて、物体が退いた直後の画素にノイズと暗い縁を出す。
    // 画素ごとの遮蔽は合成(PsCloudComposite)がフル解像度で行う。ブロック全体がジオメトリなら雲情報なし = 距離を負に。
    Texture2D<float4> depthTex = (DescriptorHandle<Texture2D<float4>>)c.depthTextureIndex;
    float depth = 1.0e9;
    {
        const int2 blockOrigin = int2(uint2(input.position.xy) * divisor);
        for (uint by = 0u; by < divisor; ++by)
        {
            for (uint bx = 0u; bx < divisor; ++bx)
            {
                depth = min(depth, depthTex.Load(int3(blockOrigin + int2(bx, by), 0)).x);
            }
        }
    }
    float tGeometry = 1.0e9;
    if (depth > 0.0)
    {
        tGeometry = length(CloudUnprojectClip(c, float3(ndc, depth)) - origin);
        result.distanceKm = tGeometry; // 全画素ジオメトリのブロック: 雲より手前なら雲情報なし
        if (tGeometry <= tStart)
        {
            result.distanceKm = -tGeometry; // 負 = このブロックに雲の情報は無い(再構成が隣ブロックで補う)
            return result;
        }
        tEnd = min(tEnd, tGeometry);
    }

    const CloudTextures tex = LoadCloudTextures(c);

    // ---- デバッグ可視化 ----
    if (c.debugMode != 0)
    {
        float debugValue = 0.0;
        const float debugStep = (tEnd - tStart) / 64.0;
        for (uint di = 0; di < 64; ++di)
        {
            const float tt = tStart + debugStep * (float(di) + 0.5);
            const float3 posKm = origin + dir * tt;
            CloudSample s = ProfileAt(c, tex, posKm);
            if (c.debugMode == kCloudDebugDimensionalProfile)
            {
                debugValue = max(debugValue, s.dimensionalProfile);
            }
            else if (c.debugMode == kCloudDebugNoiseComposite)
            {
                CloudSample flat = s;
                flat.dimensionalProfile = max(s.dimensionalProfile, 0.5);
                flat.detailType = 0.5;
                debugValue = max(debugValue, SampleNoiseComposite(c, tex.noiseTex, flat, posKm, tt));
            }
            else if (s.dimensionalProfile > kDimensionalProfileThreshold)
            {
                debugValue = max(debugValue, SampleCloudDensity(c, tex.noiseTex, s, posKm, tt));
            }
        }
        result.scattering = float4(debugValue, debugValue, debugValue, 1.0);
        return result;
    }

    // ジッタはフル解像度の画素座標で評価する。低解像度座標だと 4x4 ブロック内の 16 位相が「同じ空間値 + フレーム定数」
    // になり、地平線帯(最小ステップ 0.3km 級で最初の数サンプルが結果を決める)ではフレームごとの定数オフセットが
    // 位相ごとの明度バイアスとして再構成に固定される(計測: 位相平均 136〜147 の 2x2 市松)。
    // 位相は「この画素を担当する回数」で進める。画素を直接マーチするのは divisor² フレームに 1 回なので、フレーム番号の
    // ままだと 64 フレーム周期のうち同じ画素が使えるのは 64 / divisor²(4x4 で 4)通りだけになり、静止した空を
    // 長く映しても積分位置が増えない。
    const float jitter = InterleavedGradientNoise(pixPos, gViewParams.frameIndex / (divisor * divisor));
    const float cosTheta = dot(dir, c.sunDirection);
    // 一次・二次の散乱は同じ位相関数(別々の関数を 2 本持たない。違いを持たせるときは CloudPhase の引数で)。
    const float phasePrimary = CloudPhase(c, cosTheta, 1.0);
    const float phaseSecondary = phasePrimary;

    // 太陽の大気透過率: 層の下端高度と上端高度で 2 回引き、サンプルの heightFraction で補間する
    // (夕方は層の上下で透過率が数倍違い、雲頂が先に赤くなる)。天頂角は入射点のもの。
    float3 sunTransmittance = 1.0;    // 層下端
    float3 sunTransmittanceTop = 1.0; // 層上端
    const float3 entryKm = origin + dir * tStart;
    const float sunZenithCos = dot(c.sunDirection, entryKm / max(length(entryKm), 1.0e-6));
    if (c.transmittanceLutIndex != 0xFFFFFFFF)
    {
        Texture2D<float4> transmittanceLut = (DescriptorHandle<Texture2D<float4>>)c.transmittanceLutIndex;
        float2 transmittanceUv;
        const float bottomHeight = c.bottomRadiusKm + max(c.layerMinKm, 1.0e-3);
        TransmittanceLutUvFromRadii(c.bottomRadiusKm, c.topRadiusKm, bottomHeight, sunZenithCos, transmittanceUv);
        sunTransmittance = transmittanceLut.SampleLevel(gSkyLinearClampSampler, transmittanceUv, 0).rgb;
        const float topHeight = c.bottomRadiusKm + max(c.layerMaxKm, c.layerMinKm + 1.0e-3);
        TransmittanceLutUvFromRadii(c.bottomRadiusKm, c.topRadiusKm, topHeight, sunZenithCos, transmittanceUv);
        sunTransmittanceTop = transmittanceLut.SampleLevel(gSkyLinearClampSampler, transmittanceUv, 0).rgb;
    }
    // 惑星の影: 入射点から太陽方向が地表に当たる(太陽が地平線下)なら直射なし。透過率 LUT は地面方向で
    // 大きな値を返すので、これが無いと日没後も雲が照らされ続ける(SkyRayMarching の earthShadow と同じ)。
    const float sunHorizonCos = dot(c.sunDirection, entryKm / max(length(entryKm), 1.0e-6));
    const float entryAltitude = max(length(entryKm) - c.bottomRadiusKm, 0.0);
    const float horizonCosAtEntry = -sqrt(entryAltitude * (2.0 * c.bottomRadiusKm + entryAltitude)) / (c.bottomRadiusKm + entryAltitude);
    const float earthShadow = smoothstep(horizonCosAtEntry - 0.02, horizonCosAtEntry + 0.02, sunHorizonCos);
    const float3 sunColor = c.sunIlluminance * sunTransmittance * earthShadow;       // 層下端の太陽照度
    const float3 sunColorTop = c.sunIlluminance * sunTransmittanceTop * earthShadow; // 層上端
    // 等方 in-scatter の入力は「立体角平均の放射輝度」= SH バンド 0 × Y0(IsotropicRadianceSh)。
    // 以前の EvaluateIrradianceSh(上) × 0.25 は面向けの余弦重み積分を使っており、一様な空で 1/2 に
    // なっていた(ずれ幅は空の角度分布依存なので定数倍では直らない)。高さ勾配(0.5 + 0.5h)は
    // 上半球が見える割合の粗い近似。
    const float3 skyInscatter = (c.skyIrradianceShIndex != 0xFFFFFFFF)
        ? IsotropicRadianceSh(c.skyIrradianceShIndex)
        : sunColor * 0.04; // SH 無し時の従来値(0.16 × 0.25)を維持
    // 地面バウンス: 地面の放射輝度 = アルベド × E_sun × cosZ / π。下半球(立体角 2π)からの等方 in-scatter は
    // その 1/2。雲底側(1-h)へ加算する(以前の lerp(地面, 空, h) は地面項が空より暗く雲底を落としていた)。
    const float3 groundBounce = c.groundAlbedo * sunColor * max(sunZenithCos, 0.0) * INV_PI * 0.5;

    // ---- ステップ(2022 p39)。成長は 16384m で打ち切り、全体のステップ数で上限を守る。 ----
    const float3 upAtCamera = origin / max(length(origin), 1.0e-3);
    const float zenithness = saturate(abs(dot(dir, upAtCamera)));
    const float stepBudget = lerp(float(c.stepCountHorizon), float(c.stepCountZenith), zenithness);
    const float minStepKm = max((tEnd - tStart) / stepBudget, 0.003);

    float3 directRadiance = 0.0;
    float3 ambientRadiance = 0.0;
    float absorption = 0.0;
    float weightedDistance = 0.0;
    float opacitySum = 0.0;

    // 粗/細ステップ(2017 p80-82 / 2023 p95): 空領域は粗ステップ(×3)で dimensional profile だけを読み、
    // 雲に当たったら一歩戻って細ステップへ。細ステップで密度 0 が 10 回続いたら粗へ戻す。
    const uint maxIterations = hasLayer ? (uint(stepBudget) + 8u) : 0u;
    const float kCoarseScale = max(c.coarseStepScale, 1.0);
    bool fine = kCoarseScale <= 1.0; // 1 なら常に細ステップ(切替なし)
    uint zeroRun = 0u;
    float t = tStart;
    for (uint i = 0u; i < maxIterations; ++i)
    {
        if (t >= tEnd)
        {
            break;
        }
        const float fineStepKm = max(0.003 + (0.06 * min(t, 16.384)) / 16.384, minStepKm);
        const float stepKm = CloudMarchStepKm(fine ? fineStepKm : fineStepKm * kCoarseScale, tEnd - t);
        const float sampleT = min(t + stepKm * jitter, tEnd);
        const float3 posKm = origin + dir * sampleT;

        // 空領域判定(2022 p40: dimensional profile のみ)。NDF はステップ長に合わせた mip で読む
        // (地平線帯: 0.3km 級のステップで 31m テクセルを点サンプルすると横縞/ブロック状のノイズ)。
        CloudSample s = ProfileAtLod(c, tex, posKm, CloudNdfLodForStep(c, stepKm) * c.stepLodScale);
        if (s.dimensionalProfile <= kDimensionalProfileThreshold)
        {
            if (fine && kCoarseScale > 1.0 && ++zeroRun >= 10u)
            {
                fine = false;
            }
            t += stepKm;
            continue;
        }
        if (!fine)
        {
            // 粗ステップでヒット: 一歩戻って細ステップへ(境界を取りこぼさない)。
            fine = true;
            zeroRun = 0u;
            t = max(t - stepKm, tStart);
            continue;
        }
        {
            // ステップ足元の LOD: 1 ステップがテクセル数個分になる遠景/地平線(予算で最小ステップが 0.3km 級)では
            // 距離 mip だけだとノイズを点でサンプルして粒立つ。ステップ長に合わせて mip を上げ、積分を平滑にする。
            const float distMip = log2(1.0 + abs(sampleT * c.mipDistanceScale));
            const float stepMip = max(log2(max(stepKm / max(2.0 * c.noiseTexelKm, 1.0e-4), 1.0)), 0.0) * c.stepLodScale;
            const float mipBias = max(stepMip - distMip, 0.0);
            const float density = SampleCloudDensity(c, tex.noiseTex, s, posKm, sampleT, mipBias);
            if (density <= 0.0)
            {
                if (kCoarseScale > 1.0 && ++zeroRun >= 10u)
                {
                    fine = false;
                }
            }
            else
            {
                zeroRun = 0u;
                const CloudLightEnergy e = EvaluateLightEnergy(c, tex, s, posKm, sampleT, stepKm, cosTheta, phasePrimary, phaseSecondary,
                    absorption > 0.3); // 2015 p86: alpha 0.3 以降は軽量ライトマーチ
                const float h = saturate(s.heightFraction);
                const float3 ambientColor = (skyInscatter * (0.5 + 0.5 * h) + groundBounce * (1.0 - h)) * c.ambientStrength;
                // 太陽の透過率は層の下端/上端の **実高度** で引いてあるので、補間も層の中の実高度で行う
                // (h は雲ごとの雲底〜雲頂の相対高度。それで補間すると、同じ高度でも雲の厚さで太陽色が変わる)。
                const float layerHeight = saturate((length(posKm) - c.bottomRadiusKm - c.layerMinKm) / max(c.layerMaxKm - c.layerMinKm, 1.0e-3));
                const float3 sunColorAt = lerp(sunColor, sunColorTop, layerHeight);

                // 積分(2022 p61)。sampled_density はステップ長で正規化した不透明度(逸脱: 可変ステップのため)。
                // front-to-back: 可視量は「このサンプルまでの」透過率 (1 - absorption) で決まる。更新後の値を
                // 使うと不透明度 1 のサンプルの寄与が 0 になり(遠景の大きいステップで顕著)エネルギーが消える。
                const float sampleOpacity = CloudStepOpacity(density, c.extinction, stepKm);
                const float visible = sampleOpacity * (1.0 - absorption);
                absorption += visible;
                directRadiance += e.direct * sunColorAt * visible;
                ambientRadiance += e.ambient * ambientColor * visible;
                weightedDistance += sampleT * visible;
                opacitySum += visible;
                if (absorption > 0.995)
                {
                    absorption = 1.0;
                    break;
                }
            }
        }
        t += stepKm;
    }

    // ---- 2.5D cirrus(2022 p62-68): 上端シェルで 1 サンプル。カメラが cirrus より下なら 3D 層の最後の
    //      サンプルとして、cirrus より上(層を見下ろす)なら手前なので先に統合する。 ----
    const bool cameraBelowCirrus = length(origin) < c.bottomRadiusKm + c.cirrusAltitudeKm;
    if (!cameraBelowCirrus)
    {
        // 上から見下ろす場合: cirrus は 3D 層より手前。層の積分結果を後ろへ回す(premult 合成の順序を保つ)。
        const float2 hit = RaySphere(origin, dir, c.bottomRadiusKm + c.cirrusAltitudeKm);
        const float tCirrus = hit.x;
        if (tCirrus > 0.0 && tCirrus < tGeometry)
        {
            const float3 posKm = origin + dir * tCirrus;
            const CloudNdf n = SampleCloudNdf(c, tex.ndfA, tex.ndfB, posKm.xy);
            const float cirrus = CirrusDensity(c, tex, posKm.xy, n.cirrusCoverage, n.cirrusType);
            if (cirrus > 0.0)
            {
                const float sampleOpacity = saturate(cirrus * 0.9);
                float direct;
                float ambient;
                CirrusLighting(c, tex, posKm.xy, n, cirrus, phasePrimary, phaseSecondary, direct, ambient);
                // 手前に置く: 既存(層)の寄与を (1 - sampleOpacity) で減らし、cirrus を先頭に足す。
                directRadiance = direct * sunColorTop * sampleOpacity + directRadiance * (1.0 - sampleOpacity);
                ambientRadiance = ambient * skyInscatter * c.ambientStrength * sampleOpacity + ambientRadiance * (1.0 - sampleOpacity);
                weightedDistance = tCirrus * sampleOpacity + weightedDistance * (1.0 - sampleOpacity);
                opacitySum = sampleOpacity + opacitySum * (1.0 - sampleOpacity);
                absorption = sampleOpacity + absorption * (1.0 - sampleOpacity);
            }
        }
    }
    else if (absorption < 0.995)
    {
        const float2 hit = RaySphere(origin, dir, c.bottomRadiusKm + c.cirrusAltitudeKm);
        const float tCirrus = hit.y;
        if (tCirrus > 0.0 && tCirrus < tGeometry)
        {
            const float3 posKm = origin + dir * tCirrus;
            const CloudNdf n = SampleCloudNdf(c, tex.ndfA, tex.ndfB, posKm.xy);
            const float cirrus = CirrusDensity(c, tex, posKm.xy, n.cirrusCoverage, n.cirrusType);
            if (cirrus > 0.0)
            {
                float direct;
                float ambient;
                CirrusLighting(c, tex, posKm.xy, n, cirrus, phasePrimary, phaseSecondary, direct, ambient);
                const float sampleOpacity = saturate(cirrus * 0.9);
                const float visible = sampleOpacity * (1.0 - absorption);
                absorption += visible;
                directRadiance += direct * sunColorTop * visible;
                ambientRadiance += ambient * skyInscatter * c.ambientStrength * visible;
                weightedDistance += tCirrus * visible;
                opacitySum += visible;
            }
        }
    }

    float3 luminance = directRadiance + ambientRadiance;
    // 雲に当たらなかった画素の代表距離: ジオメトリがあればその距離、無ければ無限遠(0 や tStart=0 だと
    // 再投影点がカメラに退化して非担当画素が隣サンプルへフォールバックする)。
    const float meanDistanceKm = (opacitySum > 1.0e-4) ? (weightedDistance / opacitySum)
        : ((depth > 0.0) ? tGeometry : 10000.0);

    // 大気(2022 p187: 不透明度加重の平均距離で大気散乱をブレンド)。
    if (absorption > 0.0)
    {
        const float4 ap = SampleAerialPerspective(c, uv, meanDistanceKm);
        luminance = luminance * (1.0 - ap.a) + ap.rgb * absorption;
    }

    result.scattering = float4(luminance, absorption);
    result.distanceKm = meanDistanceKm;
    return result;
}

// ---- 雲影マップ(資料外): 太陽方向の正射影透過率。 ----
[numthreads(8, 8, 1)]
[shader("compute")]
void CsCloudShadowMap(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    const CloudRayMarchingPassConstants pc = gCloudRayMarchingConstants;
    const VolumetricCloudsConstants c = pc.clouds;
    const uint res = max(pc.shadowResolution, 1u);
    if (any(dispatchThreadId.xy >= uint2(res, res)))
    {
        return;
    }
    const float2 f = (float2(dispatchThreadId.xy) + 0.5) / float(res) - 0.5;
    const float3 origin = pc.shadowCenterKm + pc.shadowAxisU * (f.x * pc.shadowExtentKm) + pc.shadowAxisV * (f.y * pc.shadowExtentKm);

    float transmittance = 1.0;
    // 射影平面はカメラを通り太陽に直交するので、平面上の点は層の下/中/上のどこにもあり得る。
    // 受光点は層より下と仮定し、平面点を通る太陽方向の直線と層シェルの「上向き交点」区間
    // [iBottom.y, iTop.y](負の t も可)を丸ごとマーチする(GetCloudLayerRange は前方しか見ないため、
    // 太陽と反対側の遠方で平面点が層の上へ出ると影が消えていた)。
    const float3 upAtOrigin = origin / max(length(origin), 1.0e-3);
    const float sunElevation = dot(c.sunDirection, upAtOrigin);
    const float2 iBottom = RaySphere(origin, c.sunDirection, c.bottomRadiusKm + c.layerMinKm);
    const float2 iTop = RaySphere(origin, c.sunDirection, c.bottomRadiusKm + c.layerMaxKm);
    if (sunElevation > 0.01 && iTop.y > iBottom.y && iBottom.y > -1.0e5)
    {
        const float tStart = iBottom.y;
        const float tEnd = min(iTop.y, tStart + c.maxMarchKm);
        const CloudTextures tex = LoadCloudTextures(c);
        const uint kSteps = 24u;
        const float stepKm = (tEnd - tStart) / float(kSteps);
        float opticalDepth = 0.0;
        for (uint i = 0u; i < kSteps; ++i)
        {
            const float3 posKm = origin + c.sunDirection * (tStart + (float(i) + 0.5) * stepKm);
            CloudSample s;
            opticalDepth += DensityAt(c, tex, posKm, 8.0, s) * c.extinction * stepKm;
        }
        opticalDepth *= 1.0 + c.precipitation * c.rainAbsorption;
        transmittance = 0.85 * exp(-opticalDepth) + 0.15 * exp(-opticalDepth * 0.1);
    }
    RWTexture2D<float4> output = (DescriptorHandle<RWTexture2D<float4>>)pc.shadowUavIndex;
    output[dispatchThreadId.xy] = float4(transmittance, 0.0, 0.0, 0.0);
}

// ---- 太陽/天頂方向密度グリッド(2023 p123-124): 各ボクセルから太陽方向(R)と天頂方向(G)へ層の上端まで
//      密度を積分して保存する。8 フレーム償却(sunGridSliceBegin からのスライスだけ書く)。 ----
[numthreads(8, 8, 1)]
[shader("compute")]
void CsCloudSunDensityGrid(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    const CloudRayMarchingPassConstants pc = gCloudRayMarchingConstants;
    const VolumetricCloudsConstants c = pc.clouds;
    const uint res = max(pc.sunGridResolutionXY, 1u);
    const uint resZ = max(pc.sunGridResolutionZ, 1u);
    if (any(dispatchThreadId.xy >= uint2(res, res)))
    {
        return;
    }
    const uint z = pc.sunGridSliceBegin + dispatchThreadId.z;
    if (z >= resZ)
    {
        return;
    }
    const float altitude = c.layerMinKm + (float(z) + 0.5) / float(resZ) * (c.layerMaxKm - c.layerMinKm);
    const float2 xy = pc.sunGridWriteOriginKm.xy + ((float2(dispatchThreadId.xy) + 0.5) / float(res) - 0.5) * pc.sunGridWriteExtentKm;
    // 読み側は球面高度。原点から離れても同じ高度のボクセルを生成する。
    const float3 posKm = CloudGridPositionKm(xy, c.bottomRadiusKm, altitude);
    const CloudTextures tex = LoadCloudTextures(c);
    // 焼き込みは常に高品質側(cheap なし)。可視サンプルの軽量経路とは点数だけが違う。
    const float sunOd = IntegrateCloudLight(c, tex, posKm, false, false, 0u);
    const float skyOd = IntegrateCloudLight(c, tex, posKm, true, false, 0u);
    RWTexture3D<float4> output = (DescriptorHandle<RWTexture3D<float4>>)pc.sunGridUavIndex;
    output[uint3(dispatchThreadId.xy, z)] = float4(sunOd, skyOd, 0.0, 0.0);
}
