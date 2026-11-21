module "ZnShaders.VolumetricClouds.Common";
import ZnShaders.VolumetricClouds.CloudMath;

import ZnShaders.SkyAtmosphere.Common; // gSkyLinearClampSampler(s2) / UnprojectClipByColumns(RaySphere は本モジュールで定義)

// ボリューメトリック雲 "Skies": Nubis Evolved(SIGGRAPH 2022)の Vertical Profile Model + 2.5D cirrus を骨格に、
// Nubis³(SIGGRAPH 2023)のノイズ/サンプラ改良を取り込む。座標系は SkyAtmosphere と同じスカイ空間
// (惑星中心原点・Z-up・km)。資料の式は verbatim、逸脱は各所に明記。
//
// NDF(Nubis Data Fields, 2022 p17-20, p64): 16km × 16km の 2D フィールド。
//   Vertical Profile Model: Min Height, Max Height(0..1 → [layerMinKm, layerMaxKm]), Coverage, Bottom Type, Top Type
//   2.5D(cirrus):           Coverage, Type
//   本実装の格納: ndfA = (coverage, bottomType, topType, minHeight01)、ndfB = (maxHeight01, cirrusCoverage, cirrusType, influenceMask)
//   NDF 生成器(手続き・毎フレーム)と Influence NDF(外部テクスチャ + マスク)を mask でブレンド(2022 p74-76)。
// 密度(2022 p28-34, 2023 p95-118):
//   vertical_profile     = TopTypeLUT(topType, h) × BottomTypeLUT(bottomType, h)
//   dimensional_profile  = vertical_profile × cloud_coverage
//   wispy_noise          = lerp(noise.r, noise.g, dp)
//   billowy_noise        = lerp(noise.b × 0.3, noise.a × 0.3, pow(dp, 0.25))
//   noise_composite      = lerp(wispy_noise, billowy_noise, detail_type)
//   cloud_density        = saturate(noise_composite - (1 - dp))
//   近距離は二重折り返し高周波(hhf)へブレンド(2023 p113-114)、風はノイズと NDF の両方をスクロール(2022 p37)。

public struct VolumetricCloudsConstants
{
    public float4 skyInvViewProjCol0;
    public float4 skyInvViewProjCol1;
    public float4 skyInvViewProjCol2;
    public float4 skyInvViewProjCol3;

    public float3 cameraPosKm;
    public float bottomRadiusKm;

    public float3 sunDirection;      // 太陽へ向かう方向(スカイ空間)
    public float layerMinKm;         // NDF Min/Max Height 0..1 が写る高度範囲(2022: 256m〜2048m)

    public float3 sunIlluminance;
    public float layerMaxKm;

    public float2 screenResolution;
    public float cirrusAltitudeKm;   // 2.5D cirrus の高度(2022: 範囲の上端 2048m)
    public float ndfExtentKm;        // NDF の 1 辺(16km)

    public float3 windOffsetKm;      // 風のスクロール(km。ノイズと NDF の両方)
    public float noiseScale;         // 128^3 ノイズの周波数(1/km)

    public float hhfDistanceKm;      // この距離未満で二重折り返し高周波へブレンド(2023: 150m)
    public float mipDistanceScale;   // mip = log2(1 + dist × これ)(2023 p96)
    public float extinction;         // 密度 1 の消散係数(1/km)
    public float billowyScale;       // billowy の 0.3 係数への倍率(1 = 資料どおり。逸脱用)

    public float phaseForwardG;      // 2 ローブ HG の前方 g(0.7)。オクターブごとに msEccentricity 倍
    public float phaseBackwardG;     // 同 後方 g(-0.2。順光で雲全体が明るくなる)
    public float phaseLobeMix;       // 後方ローブの重み(0.5)
    public float msDepthPower;       // cMultipleScatteringDepthPower

    public float msHeightPower;      // cMultipleScatteringHeightPower
    public float ambientStrength;
    public float groundAlbedo;       // 地面バウンス(資料外: 空 SH + 地面)
    public float lightEnergyScale;   // 直射エネルギー倍率(art)

    public uint baseNoiseIndex;      // 128^3 RGBA8: R=LF Curly-Alligator, G=HF Curly-Alligator, B=LF Alligator, A=HF Alligator
    public uint ndfAIndex;           // 生成 NDF A
    public uint ndfBIndex;           // 生成 NDF B
    public uint vpLutIndex;          // 128^2 RG: R=TopType LUT(x=type, y=height), G=BottomType LUT

    public uint cirrusTexIndex;      // 512^2 RGB: cr_streaky / cr_wispy / cr_round
    public uint depthTextureIndex;
    public uint skyIrradianceShIndex;
    public uint transmittanceLutIndex;

    public uint aerialPerspectiveLutIndex;
    public uint debugMode;           // 0 通常 2 dimensional profile 3 noise composite 4 density
    public uint resolutionDivisor;   // 1/2/4(2022: 4 = 4x4 の 1/16 更新)
    public uint subPixelIndex;

    public float topRadiusKm;
    public float noiseTexelKm;
    public float timeSeconds;
    public float maxMarchKm;

    public uint stepCountZenith;     // 2022 PS5: 96
    public uint stepCountHorizon;    // 2022 PS5: 180
    public uint lightSampleCount;    // 2022 PS5: 10
    public float lightMarchKm;       // 2022: 256m

    public float cirrusScaleKm;      // cirrus テクスチャ 1 タイル長
    public float precipitation;      // 天候: 吸収増(2015 由来。資料外)
    public float rainAbsorption;
    public float ambientOcclusionScale; // 2023 p144 の exp(-summed_ambient_density) に掛ける係数(物理光学的深さだと雲底が真っ黒になる)

    // 太陽/天頂方向の密度和グリッド(2023 p123-124: 先頭 2 サンプル以降を 256x256x32 の事前計算から引く)。
    public float3 sunGridOriginKm;   // 読み側グリッドの XY 中心(スカイ空間 km。z 未使用)
    public float sunGridExtentKm;    // XY の 1 辺

    public uint sunGridIndex;        // RG16F 3D SRV(R=太陽方向 od、G=天頂方向 od。消散係数込み)
    public uint sunGridValid;        // 0 = 未完成(明示サンプルへフォールバック)
    public float sunGridMinZKm;      // グリッド生成時の層下端/上端(z 軸の写像)
    public float sunGridMaxZKm;

    public float coarseStepScale;    // 粗ステップの倍率(1 = 粗/細切替なし)。2022 型の dp 判定は安価なので既定 1(実測で逆効果)
    // 多重散乱オクターブ(消散・寄与・位相偏心を段階的に弱めた項の和。厚い雲の内部を柔らかく明るくする)
    public uint msOctaves;           // 1 = オクターブなし(2022 の Beer-Lambert × 位相のみ)
    public float msAttenuation;      // オクターブごとの光学的深さ倍率(a)
    public float msContribution;     // オクターブごとの寄与倍率(b)

    public float msEccentricity;     // オクターブごとの HG g 倍率(c)
    public float stepLodScale;       // ステップ長由来の noise LOD(mip = log2(step / 2texel) × これ。0 = 無効)。遠景の大ステップで粒立ちを抑える
    public float ndfTexelKm;         // NDF 1 テクセルの一辺 km(= ndfExtentKm / 解像度)。ステップ長由来の NDF LOD に使う
    public float pad1;
};

public static const uint kCloudDebugDimensionalProfile = 2;
public static const uint kCloudDebugNoiseComposite = 3;
public static const uint kCloudDebugDensity = 4;

public SamplerState gCloudLinearWrapSampler : register(s3);
// LinearClamp(s2)は SkyAtmosphere.Common の gSkyLinearClampSampler を共用(同一レジスタの二重宣言は不可)。

public static const float kCloudRayDirectionDepth = 0.00001;
public static const float kDimensionalProfileThreshold = 0.005; // density_threshold(2022 p91)

public float3 CloudUnprojectClip(VolumetricCloudsConstants c, float3 clip)
{
    return UnprojectClipByColumns(c.skyInvViewProjCol0, c.skyInvViewProjCol1, c.skyInvViewProjCol2, c.skyInvViewProjCol3, clip);
}

// Remap / HenyeyGreenstein(2022 p48 verbatim・1/4π 正規化)は ZnShaders.Core.Math の Remap / HenyeyGreensteinPhase が正典。

public float2 RaySphere(float3 origin, float3 dir, float radius)
{
    const float b = dot(origin, dir);
    const float c = dot(origin, origin) - radius * radius;
    const float disc = b * b - c;
    if (disc < 0.0)
    {
        return float2(-1.0, -1.0);
    }
    const float s = sqrt(disc);
    return float2(-b - s, -b + s);
}

/** NDF サンプル(2 テクスチャ)。 */
public struct CloudNdf
{
    public float coverage;
    public float bottomType;
    public float topType;
    public float minHeightKm;   // 絶対高度(地表から)
    public float maxHeightKm;
    public float cirrusCoverage;
    public float cirrusType;
};

// NDF の繰り返しを崩す大域のずらし。
//   読む向き: 約 31.7 度回した軸(cos, sin)。スケール 0.137 = 大域ノイズ 1 周期が約 117km(16km タイルの非整数倍)。
//   LOD 5 = 16x16 テクセル(なめらかな場だけを使う)。ずらす量はタイルの 1/4(4km)、向きは大域ノイズの値域(約 0.5)で 3/4 回転。
static const float2 kCloudNdfMacroAxisU = float2(0.8508, 0.5255);
static const float2 kCloudNdfMacroAxisV = float2(-0.5255, 0.8508);
static const float kCloudNdfMacroScale = 0.137;
static const float kCloudNdfMacroLod = 5.0;
static const float kCloudNdfWarpTurns = 1.5;
static const float kCloudNdfWarpTiles = 0.25;

// NDF は風でスクロールする(2022 p37: ノイズと NDF 両方)。
// lod: NDF の mip(0 = 31m テクセル)。地平線帯ではステップ長が数百 m になり、mip 0 のまま点でサンプルすると
// coverage が行ごとにばらつき横縞/ブロック状のノイズになる。ステップ長に合わせた mip で平均を読む。
public CloudNdf SampleCloudNdf(VolumetricCloudsConstants c, Texture2D<float4> ndfA, Texture2D<float4> ndfB, float2 posXyKm, float lod)
{
    const float2 tileUv = (posXyKm - c.windOffsetKm.xy) / max(c.ndfExtentKm, 0.001);
    // タイルの繰り返しを崩す(資料外)。NDF は 16km で繰り返すので、タイルの軸に沿って見ると、どのタイルでも同じ位置に
    // ある晴れ間が一直線に並び、地平線へ収束する筋(V 字)と同じ雲の段々が見える。同じ NDF の大域ノイズ(ndfB.a)を
    // 回転 + 非整数倍に引き伸ばして読み(タイルの周期と揃わない)、その値の向きへ読む位置をずらす。
    const float2 macroUv = float2(dot(tileUv, kCloudNdfMacroAxisU), dot(tileUv, kCloudNdfMacroAxisV)) * kCloudNdfMacroScale;
    const float macro = ndfB.SampleLevel(gCloudLinearWrapSampler, macroUv, kCloudNdfMacroLod).a;
    const float warpAngle = macro * kCloudNdfWarpTurns * TWO_PI;
    const float2 uv = tileUv + float2(cos(warpAngle), sin(warpAngle)) * kCloudNdfWarpTiles;
    const float4 a = ndfA.SampleLevel(gCloudLinearWrapSampler, uv, lod);
    const float4 b = ndfB.SampleLevel(gCloudLinearWrapSampler, uv, lod);
    CloudNdf n;
    n.coverage = a.r;
    n.bottomType = a.g;
    n.topType = a.b;
    n.minHeightKm = lerp(c.layerMinKm, c.layerMaxKm, a.a);
    n.maxHeightKm = lerp(c.layerMinKm, c.layerMaxKm, b.r);
    n.cirrusCoverage = b.g;
    n.cirrusType = b.b;
    return n;
}

/** 密度サンプルの結果。 */
public struct CloudSample
{
    public float density;
    public float dimensionalProfile;
    public float coverage;
    public float type;           // topType(ms_volume の coverage×type に使う)
    public float detailType;     // ノイズ合成の wispy→billowy ブレンド
    public float heightFraction;
};

// Vertical Profile = TopType LUT × BottomType LUT(2022 p28)。
public float CloudVerticalProfile(Texture2D<float4> vpLut, float topType, float bottomType, float h)
{
    const float top = vpLut.SampleLevel(gSkyLinearClampSampler, float2(topType, h), 0.0).r;
    const float bottom = vpLut.SampleLevel(gSkyLinearClampSampler, float2(bottomType, h), 0.0).g;
    return top * bottom;
}

/**
* Dimensional profile(ノイズ読みなし。2022 p90-91 の空領域判定と同じ 3 read)。
*/
public CloudSample SampleCloudProfile(
    VolumetricCloudsConstants c,
    Texture2D<float4> ndfA,
    Texture2D<float4> ndfB,
    Texture2D<float4> vpLut,
    float3 posKm,
    float ndfLod)
{
    CloudSample s;
    s.density = 0.0;
    s.dimensionalProfile = 0.0;
    s.coverage = 0.0;
    s.type = 0.0;
    s.detailType = 0.0;
    s.heightFraction = 0.0;

    const CloudNdf n = SampleCloudNdf(c, ndfA, ndfB, posKm.xy, ndfLod);
    if (n.coverage <= 0.0 || n.maxHeightKm <= n.minHeightKm + 0.001)
    {
        return s;
    }
    const float altitudeKm = length(posKm) - c.bottomRadiusKm;
    const float h = (altitudeKm - n.minHeightKm) / (n.maxHeightKm - n.minHeightKm);
    if (h <= 0.0 || h >= 1.0)
    {
        return s;
    }
    s.coverage = n.coverage;
    s.type = n.topType;
    s.heightFraction = h;
    // ノイズ合成の wispy→billowy: 高さで billowy へ(2022 p33)。bottom type 0 = 底が濃い wispy(p20)。
    s.detailType = saturate(Remap(h, 0.0, 0.55, 0.0, 1.0) * lerp(1.0, 0.6, n.bottomType) + n.topType * 0.25);
    s.dimensionalProfile = CloudVerticalProfile(vpLut, n.topType, n.bottomType, h) * n.coverage;
    return s;
}

public CloudSample SampleCloudProfile(
    VolumetricCloudsConstants c, Texture2D<float4> ndfA, Texture2D<float4> ndfB, Texture2D<float4> vpLut, float3 posKm)
{
    return SampleCloudProfile(c, ndfA, ndfB, vpLut, posKm, 0.0);
}

public CloudNdf SampleCloudNdf(VolumetricCloudsConstants c, Texture2D<float4> ndfA, Texture2D<float4> ndfB, float2 posXyKm)
{
    return SampleCloudNdf(c, ndfA, ndfB, posXyKm, 0.0);
}

/** ステップ長(km)に対する NDF の mip: 1 ステップが NDF の 2 テクセルを超えたら平均側へ。 */
public float CloudNdfLodForStep(VolumetricCloudsConstants c, float stepKm)
{
    return max(log2(max(stepKm / max(2.0 * c.ndfTexelKm, 1.0e-4), 1.0)), 0.0);
}

// 二重折り返し高周波の最大寄与(2024 p12: blender の下限 0.9 = hhf 側 0.1)。
static const float kCloudHhfMaxWeight = 0.1;

// 2023 p113: 二重折り返し高周波(3D ノイズを再サンプルせず高周波を得る)。
float CloudHhfNoise(float4 noise, float detailType)
{
    const float hhfWisps = 1.0 - pow(abs(abs(noise.g * 2.0 - 1.0) * 2.0 - 1.0), 4.0);
    const float hhfBillows = pow(abs(abs(noise.a * 2.0 - 1.0) * 2.0 - 1.0), 2.0);
    return lerp(hhfWisps, hhfBillows, detailType);
}

/**
* ノイズ合成(2023 p95-114 / 2022 p33)。distanceKm = カメラからの距離(mip と hhf ブレンド)。
*/
public float SampleNoiseComposite(
    VolumetricCloudsConstants c,
    Texture3D<float4> noiseTex,
    CloudSample s,
    float3 posKm,
    float distanceKm,
    float mipBias)
{
    const float3 p = posKm - c.windOffsetKm; // 2023 p95 / 2022 p37
    const float mip = log2(1.0 + abs(distanceKm * c.mipDistanceScale)) + mipBias;
    const float4 noise = noiseTex.SampleLevel(gCloudLinearWrapSampler, p * c.noiseScale, mip);

    float composite = CloudNoiseComposite(noise, s.dimensionalProfile, s.detailType, c.billowyScale);

    // 近距離: 二重折り返し高周波へブレンド(2023 p113-114 / 2024 p12)。
    // 2024 版のコードで重みが判明した: blender = ValueRemap(dist, 50m, 150m, 0.9, 1.0) を
    // lerp(hhf, composite, blender) に使う。つまり hhf は「置換」ではなく最大 1 割の足し味。
    // (2023 は式のみで重みを載せていない。以前は 0..1 で全置換していた = 10 倍過剰)
    // hhfDistanceKm を外側(資料の 150m)、その 1/3 を内側(同 50m)として比を保つ。
    const float hhfOuterKm = max(c.hhfDistanceKm, 1.0e-4);
    const float hhfInnerKm = hhfOuterKm * (1.0 / 3.0);
    const float hhfBlend = kCloudHhfMaxWeight * (1.0 - saturate((distanceKm - hhfInnerKm) / max(hhfOuterKm - hhfInnerKm, 1.0e-4)));
    if (hhfBlend > 0.0)
    {
        composite = lerp(composite, CloudHhfNoise(noise, s.detailType) * lerp(1.0, 0.3 * c.billowyScale, s.detailType), hhfBlend);
    }
    return composite;
}

// 近景の縁侵食: 基本ノイズに対する周波数の倍率 / 削る強さ(密度 0 の所での最大のしきい値)/ 消える距離。
static const float kCloudEdgeErosionFrequency = 2.5;
static const float kCloudEdgeErosionStrength = 0.3;
static const float kCloudEdgeErosionFadeStartKm = 6.0;
static const float kCloudEdgeErosionFadeEndKm = 12.0;

/**
* 密度(2022 p34): saturate(noise_composite - (1 - dimensional_profile))。近景は縁侵食を足す(資料外)。
*/
public float SampleCloudDensity(
    VolumetricCloudsConstants c,
    Texture3D<float4> noiseTex,
    inout CloudSample s,
    float3 posKm,
    float distanceKm,
    float mipBias)
{
    if (s.dimensionalProfile <= kDimensionalProfileThreshold)
    {
        s.density = 0.0;
        return 0.0;
    }
    const float composite = SampleNoiseComposite(c, noiseTex, s, posKm, distanceKm, mipBias);
    s.density = CloudDensityFromComposite(composite, s.dimensionalProfile);

    // 近景の縁侵食(資料外。2015/2017 の「高周波 Worley で形の縁を削る」と同じ考え方を、同じ 128^3 の読み直しで行う)。
    // 地上から見上げる雲底は 1〜3km 先で、wispy 側の最小の房(数十 m)でも数十画素になり、縁と雲底が滑らかな塊に見える。
    // 二重折り返し高周波(hhf)は 0.5km 未満・重み 1 割なので、この距離には効かない。
    // 密度が低い所ほど強く削る(芯は変えない)。遠景は画素より細かくなるので距離で消し、読みも省く。
    // 消す距離は **サンプル位置からカメラまで** で測る(引数の distanceKm は LOD 用で、ライトの積分や密度グリッドの
    // 焼き込みは固定値を渡す)。こうすると視線・太陽方向の積分・グリッド・雲影が同じ密度場を見る。
    const float cameraDistanceKm = length(posKm - c.cameraPosKm);
    const float erosionWeight = kCloudEdgeErosionStrength
        * (1.0 - saturate((cameraDistanceKm - kCloudEdgeErosionFadeStartKm) / (kCloudEdgeErosionFadeEndKm - kCloudEdgeErosionFadeStartKm)));
    if (erosionWeight > 0.0 && s.density > 0.0)
    {
        const float3 p = posKm - c.windOffsetKm;
        const float mip = log2(1.0 + abs(distanceKm * c.mipDistanceScale)) + mipBias + log2(kCloudEdgeErosionFrequency);
        const float fine = noiseTex.SampleLevel(gCloudLinearWrapSampler, p * (c.noiseScale * kCloudEdgeErosionFrequency) + 0.61, mip).a;
        s.density = saturate(Remap(s.density, (1.0 - fine) * erosionWeight, 1.0, 0.0, 1.0));
    }
    return s.density;
}

public float SampleNoiseComposite(VolumetricCloudsConstants c, Texture3D<float4> noiseTex, CloudSample s, float3 posKm, float distanceKm)
{
    return SampleNoiseComposite(c, noiseTex, s, posKm, distanceKm, 0.0);
}

public float SampleCloudDensity(VolumetricCloudsConstants c, Texture3D<float4> noiseTex, inout CloudSample s, float3 posKm, float distanceKm)
{
    return SampleCloudDensity(c, noiseTex, s, posKm, distanceKm, 0.0);
}
