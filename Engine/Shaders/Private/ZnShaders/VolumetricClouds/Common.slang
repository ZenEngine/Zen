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
//   本実装の格納: ndfA = (coverage, bottomType, topType, minHeight01)、ndfB = (maxHeight01, cirrusCoverage, cirrusType, 未使用)
//   NDF 生成器(手続き・毎フレーム)と Influence NDF(外部テクスチャ + マスク)を mask でブレンド(2022 p74-76)。
// 密度(2022 p28-34, 2023 p95-118):
//   vertical_profile     = TopTypeLUT(topType, h) × BottomTypeLUT(bottomType, h)
//   dimensional_profile  = vertical_profile × cloud_coverage
//   wispy_noise          = lerp(noise.r, noise.g, dp)
//   billowy_noise        = 1 - 0.3 × billowyScale × (1 - lerp(noise.g, noise.b, pow(dp, 0.25)))(2023 年のコードは lerp(noise.b × 0.3, noise.a × 0.3, pow(dp, 0.25))。違いは SampleNoiseComposite の説明)
//   noise_composite      = lerp(wispy_noise, billowy_noise, detail_type)
//   cloud_density        = saturate(noise_composite - (1 - dp))
//   近距離は二重折り返し高周波(hhf)へブレンド(2023 p113-114)、風はノイズと NDF の両方をスクロール(2022 p37)。
//
// ---- 前作(Horizon Zero Dawn)の密度の式: densityModel = kCloudDensityModelLayer2017 のときだけ使う。既定は上の Forbidden West の式 ----
// 「前作」と書いた関数・定数は、Forbidden West の資料ではなく、前作の資料の式を写したもの:
//   [2015] The Real-time Volumetric Cloudscapes of Horizon: Zero Dawn(SIGGRAPH 2015)
//   [2017] Nubis: Authoring Real-Time Volumetric Cloudscapes with the Decima Engine(SIGGRAPH 2017)
//   [GDC 2022 p8〜p23] The Real-time Volumetric Superstorms of Horizon Forbidden West の冒頭にある前作の振り返り
//   雲の地図       = RGB の 3 チャンネル。R = 被覆(Perlin)、G = 被覆(Perlin-Worley)、B = 雲の種類(0 層雲 / 0.5 層積雲 / 1 積雲)[2017 p56〜p59]
//   高さの勾配     = 種類 × 高さの一覧表(The Vertical Profile Gradient)[GDC 2022 p10 / p11。層雲の式は 2017 p28]
//   base_cloud    = remap(低周波.r, -(1 - 低周波の Worley の FBM), 1, 0, 1) × 高さの勾配   [GPU Pro 7 4.3.4。図の形は GDC 2022 p15 が remap(lf, 1 - hf, 1, 0, 1)、2017 p36 が remap(lf, hf, 1, 0, 1)]
//   cloud_density = remap(base_cloud, 1 - cloud_coverage, 1, 0, 1) × cloud_coverage、最後に高周波で縁を削る(× 0.2)[GPU Pro 7 4.3.4。被覆の下限は GDC 2022 p17]
//   雲層の高さは場所によらず一定(地図に高さを持たない)。3D ノイズは 2 枚(低周波 128^3 + 高周波 32^3)[2015 p33〜p34]。
// 太陽光の式も前作のもの(CloudRayMarching.slang の EvaluateLightEnergy: [2017 p74〜p93] の式か GPU Pro 7 4.4 の式。太陽へ向かう密度の和は
// 密度をそのまま足した値。GPU Pro 7 の式は SumSunDensityPrevious = 円錐の 6 点 + 遠い 1 点、2017 年の式は SumSunDensityPrevious2017 = 7 点)。環境光とレイマーチは Forbidden West の実装のまま。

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
    public float billowyScale;       // billowy の 0.3 係数への倍率(1 = 2023 年のコードの 0.3 のまま。既定は 3.333 = 0.3 を打ち消す)

    public float phaseForwardG;      // 2 ローブ HG の前方 g(0.7)。オクターブごとに msEccentricity 倍
    public float phaseBackwardG;     // 同 後方 g(-0.2。順光で雲全体が明るくなる)
    public float phaseLobeMix;       // 後方ローブの重み(0.5)
    public float msDepthPower;       // cMultipleScatteringDepthPower

    public float msHeightPower;      // cMultipleScatteringHeightPower
    public float ambientStrength;
    public float groundAlbedo;       // 地面バウンス(資料外: 空 SH + 地面)
    public float lightEnergyScale;   // 直射エネルギー倍率(art)

    public uint baseNoiseIndex;      // 128^3 RGBA8。既定(NoiseSet 0)= R: Perlin-Worley、G / B / A: Worley [2022 p33]。NoiseSet 1 = R / G: LF / HF Curly-Alligator、B / A: LF / HF Alligator [2023 p94]
    public uint ndfAIndex;           // 生成 NDF A
    public uint ndfBIndex;           // 生成 NDF B
    public uint vpLutIndex;          // 128^2 RGB: R=TopType LUT(x=type, y=height), G=BottomType LUT、B=前作の高さの勾配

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
    public float precipitation;      // 天候: 降水の確率 0..1。吸収を増やす(資料外)。被覆と種類への効きは NDF 生成器の側(GPU Pro 7 4.3.3)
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
    public float ndfWarpTiles;       // NDF の読み位置をずらす量(タイルの割合。0 = ずらさない)

    public uint densityModel;        // 0 = Forbidden West(2022 p34)、1 = 前作(kCloudDensityModelLayer2017)
    public uint detailNoiseIndex;    // 前作の式だけが読む: 高周波の 3D ノイズ(32^3 RGB = 周波数の違う反転 Worley)
    public uint cloudMapCoverage;    // 前作の式だけが読む: 被覆に使う地図のチャンネル。0 = R(Perlin)、1 = G(Perlin-Worley)
    public float detailNoiseScale;   // 前作の式だけが読む: 高周波の 3D ノイズの周波数(1/km)

    public float3 windSkewKm;        // 風による傾き: 雲層の上端で、3D ノイズの読み位置を風下へずらす量(km。風向き × VolumetricCloudsSettings::windSkewKm)
    public float previousLightModel; // 前作の式(densityModel 1)の太陽光: 0 = GPU Pro 7(2016)の式、1 = 2017 年の講演の式(r.VolumetricClouds.PreviousLightModel)

    public uint noiseSet;            // 3D ノイズの組(r.VolumetricClouds.NoiseSet)。0 = 2022 年(Perlin-Worley + Worley)、1 = 2023 年(Curly-Alligator + Alligator)。合成で読むチャンネルが変わる
    public float stepModel;          // 雲の中の歩幅(r.VolumetricClouds.StepModel)。0 = 2022 年の式 + ステップ数の予算、1 = 2023 年の式(max(1 m, sqrt(距離 m) × 0.08 m))
    public float2 tailPad;           // 定数バッファの末尾を 16 B に揃える
};

/**
* 3D ノイズを読む位置。風で流す(2022 p37 / 2023 p95: noise_sample_pos = sample_pos - wind_direction × scroll_offset)。
* Forbidden West の資料に無く、前作の資料から補った部分(GPU Pro 7「Real-Time Volumetric Cloudscapes」4.3.4 / [2017 p45]):
*   - 風による傾き: 雲層の中の高さ(0..1)に比例して、読み位置を風下へずらす(資料は p += height_fraction × wind_direction × 500)。
*     雲頂の細部が雲底より先へ進んだ形になり、雲が風下へ傾いて見える。地図(NDF)の読み位置はずらさない(資料も 3D テクスチャの読みにだけ掛ける)。
*   - 上向きの流れ: 流す向きに、上向きの成分を風速の 0.1 倍だけ足す(資料は p += (wind_direction + (0, 0.1, 0)) × time × cloud_speed。
*     「早送りで見ると雲が上へ育つように見える」)。windOffsetKm.z に入っている(VolumetricCloudsPass が積む)。
*/
float3 CloudNoisePosition(VolumetricCloudsConstants c, float3 posKm)
{
    const float altitudeKm = length(posKm) - c.bottomRadiusKm;
    const float heightFraction = saturate((altitudeKm - c.layerMinKm) / max(c.layerMaxKm - c.layerMinKm, 1.0e-4));
    return posKm - c.windOffsetKm - c.windSkewKm * heightFraction;
}

public static const uint kCloudDensityModelVerticalProfile = 0; // Forbidden West(Nubis Evolved 2022)。既定
public static const uint kCloudDensityModelLayer2017 = 1;       // 前作(Horizon Zero Dawn。2015 / 2017 の資料)

public static const uint kCloudDebugDimensionalProfile = 2;
public static const uint kCloudDebugNoiseComposite = 3;
public static const uint kCloudDebugDensity = 4;
public static const uint kCloudDebugShapeOnly = 5; // 3D ノイズを掛ける前の形を通常の照明で描く(グレースケールの可視化ではない)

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
//   向きの場は式(SampleCloudNdf)。ずらす量は ndfWarpTiles(既定 = タイルの 1/4 = 4km)、向きは場の値域(約 0.5)で 3/4 回転。
// 向きの場の周期(タイル数)。風の移動量の折り返し周期(VolumetricCloudsPass.cpp の wrapKm)はこの倍数にする:
// 場が折り返しの周期と揃っていないと、折り返した瞬間にずらしの向きが変わり、雲の並びが飛ぶ。
static const float kCloudNdfWarpPeriodTiles = 8.0;
static const float kCloudNdfWarpTurns = 1.5;

/**
* NDF の 2 枚を読む。近景(lod < 1)は mip 0 を 3 次 B スプライン(bilinear 4 タップ)で読み、trilinear と lod で混ぜる。
* bilinear だけだと、NDF の値がテクセル(31m)ごとの折れ面になる。芯を残す密度の式では雲の表面が NDF の形をそのまま映すので、
* 折れ目が縦縞(雲の柱ごとの明暗)として見える(NDF を粗い mip で読むと縞の幅が倍になることで確認)。
* lod ≥ 1 は trilinear のまま。
*/
void SampleCloudNdfPair(VolumetricCloudsConstants c, Texture2D<float4> ndfA, Texture2D<float4> ndfB, float2 uv, float lod, out float4 a, out float4 b)
{
    // lod ≥ 1 は trilinear。lod < 1 は mip 0 の B スプラインと trilinear を lod で混ぜる(lod とともに連続に移る)。
    // 以前は lod < 3 で floor(lod) の段だけを B スプラインで読んでいて、lod が整数をまたぐと被覆・雲頂・雲底が
    // 別の解像度の値へ一斉に切り替わった(ステップ長 約 125m が最初の境界。カメラ移動で薄い房が急に痩せうる)。
    if (lod >= 1.0)
    {
        a = ndfA.SampleLevel(gCloudLinearWrapSampler, uv, lod);
        b = ndfB.SampleLevel(gCloudLinearWrapSampler, uv, lod);
        return;
    }
    const float mip = 0.0;
    const float resolution = c.ndfExtentKm / max(c.ndfTexelKm, 1.0e-6);
    const float2 st = uv * resolution - 0.5;
    const float2 base = floor(st);
    const float2 f = st - base;
    const float2 f2 = f * f;
    const float2 f3 = f2 * f;
    const float2 w0 = (1.0 - 3.0 * f + 3.0 * f2 - f3) / 6.0;
    const float2 w1 = (4.0 - 6.0 * f2 + 3.0 * f3) / 6.0;
    const float2 w2 = (1.0 + 3.0 * f + 3.0 * f2 - 3.0 * f3) / 6.0;
    const float2 w3 = f3 / 6.0;
    const float2 g0 = w0 + w1;
    const float2 g1 = w2 + w3;
    // st の整数 = テクセル中心。タップ base-1 と base を 1 回の bilinear で読む位置 = base - 1 + w1 / g0(UV へは +0.5 して解像度で割る)。
    const float2 h0 = (base - 0.5 + w1 / g0) / resolution;
    const float2 h1 = (base + 1.5 + w3 / g1) / resolution; // タップ base+1 と base+2
    const float2 p00 = float2(h0.x, h0.y);
    const float2 p10 = float2(h1.x, h0.y);
    const float2 p01 = float2(h0.x, h1.y);
    const float2 p11 = float2(h1.x, h1.y);
    a = (ndfA.SampleLevel(gCloudLinearWrapSampler, p00, mip) * g0.x + ndfA.SampleLevel(gCloudLinearWrapSampler, p10, mip) * g1.x) * g0.y
      + (ndfA.SampleLevel(gCloudLinearWrapSampler, p01, mip) * g0.x + ndfA.SampleLevel(gCloudLinearWrapSampler, p11, mip) * g1.x) * g1.y;
    b = (ndfB.SampleLevel(gCloudLinearWrapSampler, p00, mip) * g0.x + ndfB.SampleLevel(gCloudLinearWrapSampler, p10, mip) * g1.x) * g0.y
      + (ndfB.SampleLevel(gCloudLinearWrapSampler, p01, mip) * g0.x + ndfB.SampleLevel(gCloudLinearWrapSampler, p11, mip) * g1.x) * g1.y;
    if (lod > 0.0) // lod ≤ 0(近景の大半)は B スプラインだけで、trilinear の 2 タップを読まない
    {
        a = lerp(a, ndfA.SampleLevel(gCloudLinearWrapSampler, uv, lod), lod);
        b = lerp(b, ndfB.SampleLevel(gCloudLinearWrapSampler, uv, lod), lod);
    }
}

// NDF は風でスクロールする(2022 p37: ノイズと NDF 両方)。
// lod: NDF の mip(0 = 31m テクセル)。地平線帯ではステップ長が数百 m になり、mip 0 のまま点でサンプルすると
// coverage が行ごとにばらつき横縞/ブロック状のノイズになる。ステップ長に合わせた mip で平均を読む。
public CloudNdf SampleCloudNdf(VolumetricCloudsConstants c, Texture2D<float4> ndfA, Texture2D<float4> ndfB, float2 posXyKm, float lod)
{
    const float2 tileUv = (posXyKm - c.windOffsetKm.xy) / max(c.ndfExtentKm, 0.001);
    // タイルの繰り返しを崩す(資料外)。NDF は 16km で繰り返すので、タイルの軸に沿って見ると、どのタイルでも同じ位置に
    // ある晴れ間が一直線に並び、地平線へ収束する筋(V 字)と同じ雲の段々が見える。なめらかな向きの場を
    // 回転 + 非整数倍に引き伸ばして読み(タイルの周期と揃わない)、その値の向きへ読む位置をずらす。
    const float2 macroUv = tileUv / kCloudNdfWarpPeriodTiles;
    // 向きの場の周期は長くする(macroUv の 1 = 8 タイル = 128km に対して整数の波数。57〜128km)。波数を整数にするのは、
    // 場を 8 タイルで厳密に周期にして、風の折り返しで飛ばないようにするため(斜めの波なのでタイルの軸とは揃わない)。ずらす量が 4km あるので、
    // 場が短い周期で変わると、ずらした先が場所ごとに大きく違い、雲が渦状の細長い筋に引き伸ばされる(3〜5 周期では包絡表示で
    // はっきり渦が見え、遠景の雲が横長の帯になった)。
    // 向きの場は式で作る(周期の揃わない 3 つの正弦波の和。値域 0.25〜0.75)。テクスチャ(NDF の大域ノイズの LOD 5)を
    // サンプラの bilinear で読むと、重みが 8 bit(1/256 刻み)なので 1 テクセル(世界で約 7km)が 256 段 = 約 28m ごとの段になる。
    // ずらす量はタイルの 1/4(4km)あり、その段が NDF の読み位置の 10m 級の飛び = 雲の表面の規則的な縦縞(柱ごとの明暗)になった
    // (ノイズを切った包絡表示でも出る・ずらしを 0 にすると消える、で確認)。4 テクセルを Load して自前で補間する形は縞が消えるが
    // +0.3 ms(CloudPerformance 1.66 → 1.97 ms)。式はテクスチャを読まないので費用は増えない。
    const float macro = 0.5
        + 0.125 * sin(TWO_PI * (macroUv.x + macroUv.y))
        + 0.075 * sin(TWO_PI * (macroUv.x - macroUv.y) + 1.3)
        + 0.05 * sin(TWO_PI * (2.0 * macroUv.x + macroUv.y) + 4.0);
    const float warpAngle = macro * kCloudNdfWarpTurns * TWO_PI;
    const float2 uv = tileUv + float2(cos(warpAngle), sin(warpAngle)) * c.ndfWarpTiles;
    float4 a;
    float4 b;
    SampleCloudNdfPair(c, ndfA, ndfB, uv, lod, a, b);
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
    public float verticalProfile; // 前作の式だけが使う: 高さの勾配(被覆を掛ける前)
};

// Vertical Profile = TopType LUT × BottomType LUT(2022 p28)。
// Bottom Type の表(2022 p28。NoiseGen.slang の BottomTypeTexel)で雲が始まる高さ(図の黒い帯の上端。どの type も 11 / 64 行目 = 0.17 から)。
static const float kCloudBaseProfileHeight = 0.17;

public float CloudVerticalProfile(Texture2D<float4> vpLut, float topType, float bottomType, float h)
{
    const float top = vpLut.SampleLevel(gSkyLinearClampSampler, float2(topType, h), 0.0).r;
    const float bottom = vpLut.SampleLevel(gSkyLinearClampSampler, float2(bottomType, h), 0.0).g;
    return top * bottom;
}

// ===== 前作(Horizon Zero Dawn)の式。Forbidden West の資料ではない =====

/**
* 前作の高さの勾配。h = 雲層の中の高さ 0..1、type = 0 層雲 / 0.5 層積雲 / 1 積雲。
* [GDC 2022 p11]「The Vertical Profile Gradient」(種類 × 高さの一覧表の図)を読んだ表を、Vertical Profile LUT の B チャンネルから引く
* (表と読み取りの説明は NoiseGen.slang の HeightGradientProfile2017)。
* 以前は [2017 p28] の層雲の式と、[2017 p30 / p31] のゲーム画面に重ねた小さな図を測った台形を、種類で線形に混ぜていた。
* 台形(積雲 = 高さ 0.085〜0.63 が 1)は雲頂の側に傾きが無く、被覆で削っても雲頂の高さが変わらない。
*/
float CloudHeightGradient2017(Texture2D<float4> vpLut, float type, float h)
{
    return vpLut.SampleLevel(gSkyLinearClampSampler, float2(type, h), 0.0).b;
}

/**
* 前作の粗いサンプル: 被覆と高さの勾配だけ([GDC 2022 p26]「粗いサンプルは被覆と垂直プロファイルだけで作る」)。
* 地図の読み方は前作の RGB [2017 p56〜p59]: n.coverage = R(Perlin)、n.bottomType の欄 = G(Perlin-Worley)、n.topType の欄 = B(種類)。
* 生成器(NoiseGen.slang の CsCloudNdfGenerate)が densityModel に合わせてこの並びで書く。雲層は layerMinKm〜layerMaxKm で一定。
*/
CloudSample CloudProfileLayer2017(VolumetricCloudsConstants c, CloudNdf n, Texture2D<float4> vpLut, float3 posKm)
{
    CloudSample s;
    s.density = 0.0;
    s.dimensionalProfile = 0.0;
    s.coverage = 0.0;
    s.type = 0.0;
    s.detailType = 0.0;
    s.heightFraction = 0.0;
    s.verticalProfile = 0.0;
    const float coverage = c.cloudMapCoverage == 0u ? n.coverage : n.bottomType;
    const float altitudeKm = length(posKm) - c.bottomRadiusKm;
    const float h = (altitudeKm - c.layerMinKm) / max(c.layerMaxKm - c.layerMinKm, 1.0e-4);
    if (coverage <= 0.0 || h <= 0.0 || h >= 1.0)
    {
        return s;
    }
    s.coverage = coverage;
    s.type = n.topType;
    s.heightFraction = h;
    s.verticalProfile = CloudHeightGradient2017(vpLut, n.topType, h);
    s.dimensionalProfile = s.verticalProfile * coverage; // 空領域の判定と、ライティングの「雲の中の深さ」に使う値(前作の資料の量ではない)
    return s;
}

// 前作の式: 低周波・高周波の FBM の重み(GPU Pro 7「Real-Time Volumetric Cloudscapes」4.3.4 のコード: 0.625 / 0.25 / 0.125)。
static const float3 kCloudLowFreqWorleyWeights2017 = float3(0.625, 0.25, 0.125);
static const float3 kCloudHighFreqWorleyWeights2017 = float3(0.625, 0.25, 0.125);
// 前作の式: 高周波のノイズが縁を削る深さ(同 4.3.4: Remap(base_cloud_with_coverage, high_freq_noise_modifier × 0.2, 1, 0, 1))。
static const float kCloudDetailErosion2017 = 0.2;

/**
* 前作の密度。GPU Pro 7「Real-Time Volumetric Cloudscapes」4.3.4 の SampleCloudDensity の順と式:
*   low_freq_FBM  = g × 0.625 + b × 0.25 + a × 0.125
*   base_cloud    = Remap(r, -(1 - low_freq_FBM), 1, 0, 1)                (Worley の FBM で Perlin-Worley を膨らませる)
*   base_cloud   *= density_height_gradient
*   with_coverage = Remap(base_cloud, 1 - cloud_coverage, 1, 0, 1) × cloud_coverage
*   high_freq_FBM = r × 0.625 + g × 0.25 + b × 0.125
*   modifier      = mix(high_freq_FBM, 1 - high_freq_FBM, saturate(height_fraction × 10))   (雲底は反転しない = wispy、上は billowy)
*   final_cloud   = Remap(with_coverage, modifier × 0.2, 1, 0, 1)
* 資料と違う所:
*   - 被覆の remap の下限。GPU Pro 7 と [2017 p40] は `cloud_coverage` そのまま、[GDC 2022 p17] は `1 - cloud_coverage`。
*     本文の「被覆で雲を膨らませる」と合うのは後者(前者は被覆 0 で雲が全部残る)なので、後者にした。
*   - 高さの勾配は [GDC 2022 p11] の表(GPU Pro 7 は図 4.10 だけで式が無い)。
*   - 雲底で読み位置を curl ノイズでずらす処理(p.xy += curl_noise.xy × (1 - height_fraction))は入れていない(curl ノイズのテクスチャが無い)。
*   - アンビル(cloud_coverage = pow(cloud_coverage, remap(height_fraction, 0.7, 0.8, 1.0, lerp(1.0, 0.5, anvil_bias)))。[2017 p46〜p50])は入れていない。
*   - 高周波の読み位置の倍率(資料は p × 0.1。p の単位が不明)は detailNoiseScale(1/km)で持つ。
* 風による傾き(p += height_fraction × wind_direction × 500)とノイズの上向きの流れは CloudNoisePosition(windSkewKm / windRiseRatio)。
* ShapeOnly は [2017 p37]「ノイズを密度の土台に使わない場合」= ノイズを 1 に置く。
*/
float CloudDensityLayer2017(VolumetricCloudsConstants c, Texture3D<float4> noiseTex, inout CloudSample s, float3 posKm, float distanceKm, float mipBias, bool withDetail)
{
    const float threshold = min(1.0 - s.coverage, 0.999);
    if (c.debugMode == kCloudDebugShapeOnly)
    {
        s.density = saturate(Remap(s.verticalProfile, threshold, 1.0, 0.0, 1.0)) * s.coverage;
        return s.density;
    }
    const float3 p = CloudNoisePosition(c, posKm);
    const float mip = log2(1.0 + abs(distanceKm * c.mipDistanceScale)) + mipBias;
    const float4 lowFreq = noiseTex.SampleLevel(gCloudLinearWrapSampler, p * c.noiseScale, mip);
    const float lowFreqFbm = dot(lowFreq.gba, kCloudLowFreqWorleyWeights2017);
    const float baseCloud = saturate(Remap(lowFreq.r, -(1.0 - lowFreqFbm), 1.0, 0.0, 1.0)) * s.verticalProfile;
    float density = saturate(Remap(baseCloud, threshold, 1.0, 0.0, 1.0)) * s.coverage;
    if (density > 0.0 && withDetail)
    {
        Texture3D<float4> detailTex = (DescriptorHandle<Texture3D<float4>>)c.detailNoiseIndex;
        const float3 highFreq = detailTex.SampleLevel(gCloudLinearWrapSampler, p * c.detailNoiseScale, mip).rgb;
        const float highFreqFbm = dot(highFreq, kCloudHighFreqWorleyWeights2017);
        const float modifier = lerp(highFreqFbm, 1.0 - highFreqFbm, saturate(s.heightFraction * 10.0));
        density = saturate(Remap(density, modifier * kCloudDetailErosion2017, 1.0, 0.0, 1.0));
    }
    s.density = density;
    return s.density;
}

/**
* 前作の密度の軽い版: 高周波ノイズで縁を削る段を省く(GPU Pro 7 4.5.3 / [2015 p86]: 視線上の不透明度が 0.3 を超えたら、光のサンプルは低詳細の密度 = doCheaply に切り替える)。
*/
public float SampleCloudDensityLayer2017Cheap(VolumetricCloudsConstants c, Texture3D<float4> noiseTex, inout CloudSample s, float3 posKm, float distanceKm, float mipBias)
{
    if (s.dimensionalProfile <= kDimensionalProfileThreshold)
    {
        s.density = 0.0;
        return 0.0;
    }
    return CloudDensityLayer2017(c, noiseTex, s, posKm, distanceKm, mipBias, false);
}

// ===== ここまで前作の式 =====

/**
* Dimensional profile(ノイズ読みなし。2022 p90-91 の空領域判定と同じ考え方。読む回数は NDF 2 枚 × 1〜5 タップ + 表 2 回で、資料の 3 回より多い)。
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
    s.verticalProfile = 0.0;

    const CloudNdf n = SampleCloudNdf(c, ndfA, ndfB, posKm.xy, ndfLod);
    if (c.densityModel == kCloudDensityModelLayer2017)
    {
        return CloudProfileLayer2017(c, n, vpLut, posKm); // 前作の式(既定では通らない)
    }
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
    // 雲の中での高さ(雲底 0 → 最大高度 1)。Vertical Profile の表は下 17% が雲なしなので、雲底は h = 0.17 に来る。
    const float cloudHeight = saturate((h - kCloudBaseProfileHeight) / (1.0 - kCloudBaseProfileHeight));
    s.heightFraction = cloudHeight;
    // ノイズ合成の wispy→billowy: 高さで billowy へ(2022 p33)。bottom type 0 = 底が濃い wispy(p20)。
    // 資料は bottom type がノイズの種類も変えると書く([2022 p20]「どのノイズを掛けるかも決める」、[GDC 2022 p54]「上げると wispy 寄りへ」)が、式が無く、
    // [2022 p99] のノートは「Vertical Profile モデルは、高さとともにどこでも同じように wispy から billowy へ混ぜる」と書く。ここでは高さだけで決める。
    s.detailType = saturate(Remap(cloudHeight, 0.0, 0.55, 0.0, 1.0));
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
    const float3 p = CloudNoisePosition(c, posKm); // 2023 p95 / 2022 p37 + 風による傾き(前作の資料から補った)
    const float mip = log2(1.0 + abs(distanceKm * c.mipDistanceScale)) + mipBias;
    const float4 noise = noiseTex.SampleLevel(gCloudLinearWrapSampler, p * c.noiseScale, mip);

    // 合成([2023 p22〜23] の 2022 年の方式のおさらい): Perlin-Worley(R)= wispy と billowy の混ざった細部、Worley(G / B / A)= billowy の細部。
    // wispy 用と billowy 用の合成を作り、detailType(Vertical Profile Model では高さ)で線形に混ぜる。
    // 2 つの合成の組み方は 2022 年の資料に無い。2023 年のコード(ボクセル雲)と同じく、dimensional profile で粗い方から細かい方へ
    // 切り替える形にした(縁は粗く丸い房、芯ほど細かい)。2023 年の billowy の 0.3 倍の扱いは下の billowyDepth。
    // 固定の重みで足す形(G × 0.625 + B × 0.25 + A × 0.125)と比べ、縁に細かい房が立つ(2 視点で比較)。
    const float wispy = lerp(noise.r, noise.g, s.dimensionalProfile);
    // billowy は低周波・中周波の Worley(G / B)で組む。最も細かい A を使うと、雲の上の方が大きさの揃った細かい粒になる(2 視点で比較)。
    // 2023 年のノイズ(noiseSet 1)は、資料のコードどおり Alligator の低周波 / 高周波(B / A)で組む(配布パックの GetUprezzedVoxelCloudDensity:
    // billowy_noise = lerp(noise.b × 0.3, noise.a × 0.3, pow(dp, 0.25)))。以前は noiseSet 1 でも G / B を読み、HF Curly-Alligator と LF Alligator を混ぜていた。
    const float billowyDetail = c.noiseSet != 0u ? lerp(noise.b, noise.a, pow(s.dimensionalProfile, 0.25)) : lerp(noise.g, noise.b, pow(s.dimensionalProfile, 0.25));
    // billowy が削る深さ。2022 年の式 saturate(composite - (1 - dp)) は「dp から (1 - composite) を引く」のと同じで、
    // 2023 年のコード(配布パックの GetUprezzedVoxelCloudDensity)の ValueErosion(dp, noise) と分子が同じ(dp - 削る量)。
    // 2023 年は billowy の削る量を noise × 0.3 に抑えている。同じ向きに直すと composite = 1 - 0.3 × (1 - 細部) = 0.7 + 0.3 × 細部。
    // 削る深さが最大 0.3 なので、dp の高い本体は詰まったまま残り、縁と表面だけが房になる([2022 p35 → p36]「粘土の塊を彫る」)。
    // billowyScale は 0.3 への倍率(既定は 3.333。1 = この形。3.333 = 深さ 1 = 細部の値をそのまま使う以前の形で、本体まで粒に削れる)。
    const float billowyDepth = saturate(0.3 * c.billowyScale);
    const float billowy = 1.0 - billowyDepth * (1.0 - billowyDetail);
    float composite = lerp(wispy, billowy, s.detailType);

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
        // 資料の noise_composite は「削る量」(ValueErosion(dp, noise_composite))、ここの composite は「残る量」(密度 = saturate(composite - (1 - dp)))。
        // 資料の lerp(hhf, noise_composite, blender) を残る量へ移すと lerp(1 - hhf, composite, blender)。折り返しはノイズの反転で値が変わらないので、hhf は資料と同じ値。
        // 以前は反転せずに混ぜていて(向きが逆)、資料に無い倍率 lerp(1, 0.3 × billowyScale, detailType) も掛けていた。
        composite = lerp(composite, 1.0 - CloudHhfNoise(noise, s.detailType), hhfBlend);
    }
    return composite;
}

// ShapeOnly 表示で合成ノイズの代わりに使う値(1 = ノイズが残しうる最大 = 包絡)。
static const float kCloudShapeOnlyComposite = 1.0;

/**
* 密度(2022 p34): saturate(noise_composite - (1 - dimensional_profile))。式はこれだけ(濃さは消散係数で合わせる)。
* 以前は、合成を芯で 1 へ寄せ、式の後に細部の侵食・縁の侵食 3 段・近景の侵食を重ねていた(素の形だと塊が房に千切れたため)。
* その後に雲量・被覆の縁・ノイズの値域・合成の足し合わせを直した結果、素の形でも塊は割れず穴も開かない
* (基準の雲塊と通常の空 4 視点で確認。216 / 217 の比較画像)。後段は外した。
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
    if (c.densityModel == kCloudDensityModelLayer2017)
    {
        return CloudDensityLayer2017(c, noiseTex, s, posKm, distanceKm, mipBias, true); // 前作の式(既定では通らない)
    }
    if (c.debugMode == kCloudDebugShapeOnly)
    {
        // ノイズを掛ける前の形 = 包絡: 合成ノイズを上限の 1 に置き換える(密度 = dp)。縁の侵食もしない。
        // 中央値(0.6)を入れると dp < 0.4 の肩や裾が丸ごと透明になり、「元から無い」のか「表示が消した」のか区別できない。
        s.density = CloudDensityFromComposite(kCloudShapeOnlyComposite, s.dimensionalProfile);
        return s.density;
    }
    const float composite = SampleNoiseComposite(c, noiseTex, s, posKm, distanceKm, mipBias);
    // 式の後に累乗は掛けない(累乗が資料にあるのは Envelope = 2022 p105 と、2023 年のボクセル雲だけ)。以前は 0.5 乗で締めていた。
    s.density = CloudDensityFromComposite(composite, s.dimensionalProfile);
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
