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
//   ms_volume = dp × pow(coverage × type, 0.25) × pow(attenuated, DepthPower) × pow(h, HeightPower)(先頭の係数は 2023 p136)
//   Ambient = pow(1 - dp, 0.5) [2023 p144: × exp(-summed_ambient_density)]
//   位相関数は 2 ローブの HG(CloudPhase。資料は偏心率 0.2 [p48] と、複数の偏心率の合成 [p49])。積分(p61): absorption += d(1-a); intensity += E d (1-a)。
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
// 2023 p123: 先頭 2 サンプルは明示(表面付近のディテール)、以降はグリッドの事前計算値(資料は 256×256×32 を 8 フレームで償却 [2023 p124]。Zen は 128×128×32、既定 16 フレーム = r.VolumetricClouds.SunGridSlices 2)。
// サンプルごとに LOD(mip)を下げる = 遠いサンプルほど平均密度(コーン相当の平滑化)。資料に無い Zen の処理。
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

// ===== 前作(Horizon Zero Dawn)の太陽へ向かう密度の和。Forbidden West の資料ではない =====
// GPU Pro 7 4.5.3 の本文(サンプル数は資料ごとに違う: [2015 p85〜p86] は円錐 5 + 遠い 1、[2017 p95] は円錐 5、GPU Pro 7 と 2017 年のコードは 7 回のループ): 太陽へ向かう円錐の中で 6 回、その先(円錐の長さの 3 倍の位置)で 1 回、密度を読んで**そのまま足す**。
// 式の d はこの和で、消散係数も距離も倍率も掛からない(7 点すべてが最も濃くても 7 を超えない。倍率 2 / 5 を撮り比べ、5 は房の谷が暗くなりすぎ、2 は 1 と差が小さい)。Forbidden West の式が使う光学的深さ(密度 × 消散係数 × 距離。
// 厚い雲で数十)を d に入れると、減衰が効きすぎて雲の陰が黒になる([2017 p78〜p82] の夕方の絵の陰は黒くない)。
// 読む mip は 1 段粗く(GPU Pro 7: どちらの分岐も mip_level + 1)。視線上の不透明度が 0.3 を超えたら、高周波ノイズを省いた密度に切り替える(同。PreviousLightSampleDensity)。
// 以前は 0.3 を超えたあとの mip をさらに 1 段粗くしていた(資料に無い。絵の差は平均 0.2 / 255)。
// 資料と違う所: 円錐の長さは資料に無いので lightMarchKm を使う。円錐の広がり(サンプルごとの乱数のずらし)は入れていない(直線上に並べる)。
// 遠い雲の影は、3 倍の位置の 1 点だけが受け持つ(Forbidden West の密度グリッドは使わない)。
static const uint kPreviousLightConeSamples = 6u;
static const float kPreviousLightFarSampleScale = 3.0;

// 前作の光のサンプル 1 点の密度。cheap(視線上の不透明度が 0.3 を超えたあと)は高周波ノイズを省いた密度を読む(GPU Pro 7 4.5.3 / [2015 p86])。
float PreviousLightSampleDensity(VolumetricCloudsConstants c, CloudTextures t, float3 posKm, float distanceKm, float lod, bool cheap)
{
    CloudSample s = ProfileAt(c, t, posKm);
    return cheap ? SampleCloudDensityLayer2017Cheap(c, t.noiseTex, s, posKm, distanceKm, lod) : SampleCloudDensity(c, t.noiseTex, s, posKm, distanceKm, lod);
}

float SumSunDensityPrevious(VolumetricCloudsConstants c, CloudTextures t, float3 posKm, float distanceKm, bool cheap)
{
    const float stepKm = c.lightMarchKm / float(kPreviousLightConeSamples);
    const float lod = 1.0;
    float summed = 0.0;
    for (uint i = 0u; i < kPreviousLightConeSamples; ++i)
    {
        const float tKm = stepKm * float(i + 1u);
        summed += PreviousLightSampleDensity(c, t, posKm + c.sunDirection * tKm, distanceKm + tKm, lod, cheap);
    }
    const float farKm = c.lightMarchKm * kPreviousLightFarSampleScale;
    summed += PreviousLightSampleDensity(c, t, posKm + c.sunDirection * farKm, distanceKm + farKm, lod, cheap);
    return summed;
}

// 2017 年の講演のスライドのコード例(SampleCloudDensityAlongCone): 光の向きへ 1 歩ずつ 7 回(for i = 0..6)進み、そのつど密度を読んで足す。
// 読む mip は i が 2 増えるごとに 1 段粗くする(mip_level + int(i × 0.5))。GPU Pro 7 の「遠い 1 点」はこのコードには無い。
// 資料と違う所: 1 歩の長さは資料に無いので lightMarchKm / 7。円錐の広がり(p += cone_spread × noise_kernel[i] × i。乱数の単位ベクトルの表は資料で省かれている)は入れていない。
// 視線上の不透明度が 0.3 を超えたら、高周波ノイズを省いた密度を読む(GPU Pro 7 4.5.3。2017 年のコード例には無い)。mip は変えない(GPU Pro 7 もどちらの分岐も同じ mip)。
static const uint kPreviousLightConeSamples2017 = 7u;
// vertical_probability の高さの範囲。[2017 p92] の値は 0.07〜0.14 で、ノートに「この勾配の範囲は、密度モデルの高さの勾配の定義しだい」とある。
// 2017 年の勾配は雲底が高さ 0 から始まる([p28] の層雲の式 remap(h, 0, 0.1, 0, 1))。Zen の勾配([GDC 2022 p11] の図)は高さ 0.1 から始まるので、
// 資料の範囲のままだと雲のある高さでは常に 1 になり、この項が働かない(雲底が頂と同じ明るさになる)。範囲を上へ動かす(幅 0.07 は資料のまま)。
// 動かす量は撮り比べで決めた値(資料に無い)。勾配の表を図の全体に合わせる前(雲底 0.1)の高さで: +0.1(勾配の雲底のずれだけ)は絵がほぼ変わらない
// (被覆で削ったあとの雲底は高さ 0.2〜0.3 にある)。+0.15(0.22〜0.29)で雲底が灰色・頂が白になり [2017 p91] に近い。+0.2 は雲の下半分が一様な暗い灰色になる。
// 勾配の表を図の全体に合わせたあと(NoiseGen.slang の kHeightGradient2017BottomStrip。雲が高さ 0.0714 + 0.9286 × h へ動いた)は、同じ写しで 0.276〜0.341。
static const float kPreviousVerticalProbabilityLow = 0.276;
static const float kPreviousVerticalProbabilityHigh = 0.341;
static const float kPreviousInScatterStep = 1.0; // GetLightEnergy の step_size(下の EvaluateLightEnergy の説明)

float SumSunDensityPrevious2017(VolumetricCloudsConstants c, CloudTextures t, float3 posKm, float distanceKm, bool cheap)
{
    const float stepKm = c.lightMarchKm / float(kPreviousLightConeSamples2017);
    float summed = 0.0;
    for (uint i = 0u; i < kPreviousLightConeSamples2017; ++i)
    {
        const float tKm = stepKm * float(i + 1u);
        const float lod = float(i / 2u);
        summed += PreviousLightSampleDensity(c, t, posKm + c.sunDirection * tKm, distanceKm + tKm, lod, cheap);
    }
    return summed;
}
// ===== ここまで前作の密度の和 =====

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

/**
* Forbidden West の太陽光 [2022 p43]: Direct = Transmittance × Primary Phase + ms_volume × Secondary Phase(lightEnergyScale は掛けない)。
* summed = 太陽へ向かう光学的深さ。3D の雲と 2.5D の巻雲が同じ式を使う([2022 p67]「3D の雲と同じライティングのコードを使う」)。
*/
float CloudDirectScattering(VolumetricCloudsConstants c, float dimensionalProfile, float coverage, float type, float heightFraction,
    float summed, float cosTheta, float phasePrimary, float phaseSecondary)
{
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

    // 先頭の係数は dimensional profile そのもの(2023 p136: `ms_volume = dimensional_profile`)。2022 p54 の
    // `Remap(dp × step_size, 0.1, 1, 0, 1)` は、ステップを m で入れると 20m 刻みで dp = 0.05 から上が全部 1 になり、
    // 雲の内側へ向かう勾配を作れない(step_size の単位は資料に無い)。
    float msVolume = dimensionalProfile * pow(max(coverage * type, 1.0e-4), 0.25);
    msVolume *= pow(max(attenuatedLight, 1.0e-4), c.msDepthPower);
    msVolume *= pow(max(heightFraction, 1.0e-4), c.msHeightPower);
    return scatteredLight + msVolume * phaseSecondary;
}

CloudLightEnergy EvaluateLightEnergy(VolumetricCloudsConstants c, CloudTextures t, CloudSample s, float3 posKm,
    float distanceKm, float stepKm, float cosTheta, float phasePrimary, float phaseSecondary, bool cheapLight)
{
    // 雨雲: 降水でライティング用の密度を増やす(GPU Pro 7 4.4.5 / 4.4.6: E = 2 e^(-d p) … の p。Forbidden West の資料には無い)。
    const float absorptionScale = 1.0 + c.precipitation * c.rainAbsorption;
    const bool previousGame = c.densityModel == kCloudDensityModelLayer2017;
    float summedRaw;
    if (!previousGame) { summedRaw = SumSunDensity(c, t, posKm, distanceKm, cheapLight); }
    else if (c.previousLightModel > 0.5) { summedRaw = SumSunDensityPrevious2017(c, t, posKm, distanceKm, cheapLight); }
    else { summedRaw = SumSunDensityPrevious(c, t, posKm, distanceKm, cheapLight); }
    const float summed = summedRaw * absorptionScale;
    const float attenuatedLight = exp(-summed); // Beer-Lambert(p46)
    if (previousGame)
    {
        // ===== 前作(Horizon Zero Dawn)の太陽光。Forbidden West の資料ではない =====
        // previousLightModel 1(既定)= 2017 年の講演の式、0 = 下の GPU Pro 7 の式。環境光はどちらも Forbidden West のもの(前作の式は資料に無い)。
        // GPU Pro 7「Real-Time Volumetric Cloudscapes」4.4.6: E = 2 × e^(-d p) × (1 - e^(-2d)) × HG(θ, g)、g = 0.2(4.4.3)。
        //   e^(-d p) = Beer の法則(p = 雨雲の吸収の倍率)、1 - e^(-2d) = 縁を暗くする項(powdered sugar)、HG は 1 本。
        // d は太陽へ向かう密度の和(光学的深さではない)。GPU Pro 7 の式は SumSunDensityPrevious(円錐の 6 点 + 遠い 1 点)、2017 年の式は SumSunDensityPrevious2017(7 点)。
        // 多重散乱の近似と ms_volume(Forbidden West の項)は足さない。環境光の項は資料に無いので、Forbidden West のものをそのまま使う。
        CloudLightEnergy previous;
        if (c.previousLightModel > 0.5)
        {
            // 出荷版の式 [2017 p74〜p93]。Energy = 減衰 × 散乱して入ってくる確率 × 位相関数。
            //   減衰 [p85]: max(exp(-d), exp(-d × 0.25) × 0.7)。2 本目が光を雲の奥へ届かせる(多重散乱の近似。Beer の法則だけだと陰が暗すぎる [p84])。
            //   位相 [p80]: max(HG(θ, 0.6), silver_intensity × HG(θ, 0.99 - silver_spread))。silver の 2 つの値は資料に無いので、1 本目だけを使う。
            //   確率 [p89〜p92]: depth_probability = 0.05 + pow(lodded_density, remap(height, 0.3, 0.85, 0.5, 2.0))、
            //                    vertical_probability = pow(remap(height, 0.07, 0.14, 0.1, 1.0), 0.8)、積が in-scatter probability(高さの範囲は kPreviousVerticalProbabilityLow / High の説明)。
            //                    2015 年の powdered sugar(GPU Pro 7 の 1 - e^(-2d))を置き換えたもの [p91]。
            // 講演のスライド(pptx)のコード例 GetLightEnergy は、上の式に 2 つ足している(コメント「difference from slides」):
            //   attenuation_probability = max(Remap(cos_angle, 0.7, 1.0, secondary, secondary × 0.25), primary)   太陽の方を向くほど 2 本目を弱める [p85]
            //   depth_probability = lerp(0.05 + pow(...), 1.0, saturate(dl / step_size))                           光が減衰した所(陰の側)では縁の暗さを消す [p91]
            // 資料の remap は範囲の外へ伸びる([2017 p28] の定義に clamp が無い。[p93]「ライティングのモデルでは値を clamp しない」)。Zen の Remap は入力を 0〜1 に切る。
            //   cos_angle の remap は資料どおり切らない(下の式)。太陽を背にして見る雲では 2 本目が最大 5.25 倍になり、日の当たる面が明るくなる。
            //   以前は cos_angle を 0.7〜1 に収めていて、撮影の向き sunfront(太陽の仰角 50 度、カメラ yaw 200)で雲全体が暗い灰色になっていた。
            // 資料と違う所: depth_probability の指数は 0.5〜2、vertical_probability は 0.1〜1 に切ったまま(Remap)。
            //   この 2 つを切らない版は、撮り比べると雲底の陰影が消えて雲が平坦になったので採らなかった(明るさの倍率 0.3 / 0.1 / 0.05 で同じ)。
            //   step_size の単位は資料に無い。dl(密度の和。最大 7)と比べる値として kPreviousInScatterStep = 1 を置く(0.25 と 1 を撮り比べて差は小さい)。
            // lodded_density は「低い LOD で読んだ雲の密度」[p90]。ここでは mip を 2 段上げて読む(段数は資料に無い)。height は雲層の中の高さ。
            CloudSample lodded;
            const float loddedDensity = saturate(DensityAtLod(c, t, posKm, distanceKm, 2.0, lodded));
            const float h = saturate(s.heightFraction);
            const float secondaryAttenuation = exp(-summed * 0.25) * 0.7;
            const float attenuation = max(secondaryAttenuation * (1.0 - 0.75 * (cosTheta - 0.7) / 0.3), attenuatedLight); // = remap(cos_angle, 0.7, 1.0, secondary, secondary × 0.25)。範囲の外へ伸ばす
            const float depthProbability = lerp(0.05 + pow(loddedDensity, Remap(h, 0.3, 0.85, 0.5, 2.0)), 1.0, saturate(summed / kPreviousInScatterStep));
            const float verticalProbability = pow(Remap(h, kPreviousVerticalProbabilityLow, kPreviousVerticalProbabilityHigh, 0.1, 1.0), 0.8);
            // 位相関数の大きさ: [p77] のコードは `((1 - g²) / pow(1 + g² - 2 g cosθ, 3/2)) / 4.0 * PI`(4 で割ってから π を掛ける)。
            // 正規化した HG(1/4π。HenyeyGreensteinPhase)の π² 倍になる。資料の式のとおりの大きさにする(正規化した値のままだと全体が約 10 分の 1 の明るさになる)。
            const float phase2017 = HenyeyGreensteinPhase(cosTheta, 0.6) * (PI * PI);
            previous.direct = attenuation * depthProbability * verticalProbability * phase2017 * c.lightEnergyScale;
            previous.ambient = pow(saturate(1.0 - s.dimensionalProfile), 0.5)
                * exp(-SumAmbientDensity(c, t, posKm, cheapLight) * c.ambientOcclusionScale);
            return previous;
        }
        // GPU Pro 7 のコードの HG も `/ 4.0 ∗ 3.1415`(上の 2017 年の式と同じ形)だが、ここは本文の式(1/4π)のとおり正規化した値を使う。2017 年の式とは明るさが約 10 倍違う(明るさの倍率は 2017 年の式に合わせた値のまま)。
        previous.direct = 2.0 * attenuatedLight * (1.0 - exp(-2.0 * summedRaw)) * HenyeyGreensteinPhase(cosTheta, 0.2) * c.lightEnergyScale;
        previous.ambient = pow(saturate(1.0 - s.dimensionalProfile), 0.5)
            * exp(-SumAmbientDensity(c, t, posKm, cheapLight) * c.ambientOcclusionScale);
        return previous;
        // ===== ここまで前作の太陽光 =====
    }

    CloudLightEnergy e;
    e.direct = CloudDirectScattering(c, s.dimensionalProfile, s.coverage, s.type, s.heightFraction, summed, cosTheta, phasePrimary, phaseSecondary) * c.lightEnergyScale;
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

// 2.5D cirrus 密度(2022 p65 verbatim)。
float CirrusDensity(VolumetricCloudsConstants c, CloudTextures t, float2 posXyKm, float cirrusCoverage, float cirrusType)
{
    // 流す向きは、低い雲の風向きから回す。Forbidden West の資料に巻雲の風の記述は無く、前作の資料から補った部分:
    // GPU Pro 7「Real-Time Volumetric Cloudscapes」4.5.4「高い雲は、天候の風向きとは違う向きに流す(層ごとに風向きが違うのを表す)」。
    // 角度は資料に無い。ここでは 36.87 度(cos 0.8 / sin 0.6)。速さの 1.5 倍は以前からの値。
    const float2 cirrusWindOffsetKm = float2(c.windOffsetKm.x * 0.8 - c.windOffsetKm.y * 0.6, c.windOffsetKm.x * 0.6 + c.windOffsetKm.y * 0.8) * 1.5;
    const float2 uv = (posXyKm - cirrusWindOffsetKm) / max(c.cirrusScaleKm, 0.001);
    const float3 cr = t.cirrusTex.SampleLevel(gCloudLinearWrapSampler, uv, 0.0).rgb; // streaky / wispy / round
    float density = Remap(cirrusType, 0.5, 1.0, Remap(cirrusType, 0.0, 0.5, cr.r, cr.g), cr.b);
    density = pow(max(density, 1.0e-4), 1.0 - Remap(cirrusCoverage, 0.0, 1.0, -0.9, 0.9));
    density *= Remap(pow(cirrusCoverage, 3.0), 0.0, 0.5, 0.0, 1.0);
    return saturate(density);
}

// 巻雲のライティング [2022 p67]: 太陽へ向かって 4 点で密度を足し、3D の雲と同じ式(CloudDirectScattering)に入れる。
// 式に入れる値は、dimensional profile = 巻雲の密度、被覆と種類 = 巻雲のもの、高さ = 1(雲層の上端)。環境光は pow(1 - dp, 0.5)(上に雲が無いので遮蔽は 1)。
// 資料に無い値: 4 点の間隔(0.15 km)と、密度を光学的深さにする倍率(0.5)。巻雲は厚さを持たないので、消散係数 × 距離を掛けられない。
void CirrusLighting(VolumetricCloudsConstants c, CloudTextures t, float2 posXyKm, CloudNdf n, float cirrus,
    float cosTheta, float phasePrimary, float phaseSecondary, out float direct, out float ambient)
{
    float summed = 0.0;
    [unroll]
    for (int li = 1; li <= 4; ++li)
    {
        const float2 offset = c.sunDirection.xy * (0.15 * float(li));
        summed += CirrusDensity(c, t, posXyKm + offset, n.cirrusCoverage, n.cirrusType) * 0.5;
    }
    direct = CloudDirectScattering(c, cirrus, n.cirrusCoverage, n.cirrusType, 1.0, summed, cosTheta, phasePrimary, phaseSecondary) * c.lightEnergyScale;
    ambient = pow(saturate(1.0 - cirrus), 0.5);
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
    if (c.debugMode >= kCloudDebugDimensionalProfile && c.debugMode <= kCloudDebugDensity)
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
    // 画素ごとの初期位相(空間の IGN)に、**その画素を担当した回数** × 黄金比を足して回す。同じ画素が続けて取る値が
    // 0..1 を偏りなく埋めるので、履歴に数回ぶんしか残らなくても平均が早く落ち着く(1/16 更新では、新しい値の重みが
    // 1 回あたり約 0.56 = 実質 2〜4 回ぶん)。
    // 以前の形 IGN(pixel + 5.588 × n) は、位相を対角方向の平行移動で進めるので、同じ画素の値の並びに偏りが残る:
    //   n = フレーム番号 → 4x4 更新で同じ画素が使えるのは 4 通り / n = 周回数 → 1 周回の全画素が同じ平行移動で網目模様 /
    //   フル解像度 → 平均しても x 方向の縞(縦縞)が残る。
    const uint jitterVisit = gViewParams.frameIndex / (divisor * divisor);
    const uint2 jitterPixel = uint2(pixPos);
    const float jitterBase = float(PcgHash(jitterPixel.x + PcgHash(jitterPixel.y))) * (1.0 / 4294967296.0);
    const float jitter = frac(jitterBase + float(jitterVisit % 4096u) * 0.61803399);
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

    // 粗/細ステップ([2015 p80〜p82] / [GDC 2022 p26]): 空領域は粗ステップ(coarseStepScale 倍。既定 1 = 切り替えなし。資料の倍率は GPU Pro 7 のコードが同じ歩幅、2017 年のコードが 2 倍)で dimensional profile だけを読み、
    // 雲に当たったら一歩戻って細ステップへ。細ステップで密度 0 が kFineZeroRunLimit 回続いたら粗へ戻す。
    // 戻す回数は Forbidden West の資料に無い([GDC 2022 p26] は「粗いサンプルが 0 でなくなったら細かいサンプルへ」まで)。
    // 前作の資料から補った値: GPU Pro 7「Real-Time Volumetric Cloudscapes」4.5.2「細かいサンプルが 6 回続けて 0 を返したら、雲の境界の探索へ戻る」。
    const uint kFineZeroRunLimit = 6u;
    // stepModel 1 = 2023 年の歩幅 [2023 p163]: 雲の中は adaptive_step_size = max(1.0, sqrt(distance_from_camera) × 0.08)(m。1 km 先で 2.5 m、10 km 先で 8 m)。
    // 資料は雲の外を SDF の距離で進む。Zen に SDF は無いので、雲の外(dimensional profile が 0)は上の 2022 年の歩幅で進み、当たったら一歩戻って雲の中の歩幅に切り替える(粗 / 細ステップと同じ仕組み)。
    // ステップ数は予算の数倍〜十数倍になる(上限 kAdaptiveMaxIterations。費用の確認用で、既定は 0)。
    const bool adaptiveStep = c.stepModel > 0.5;
    const uint kAdaptiveMaxIterations = 2048u;
    const uint maxIterations = hasLayer ? (adaptiveStep ? kAdaptiveMaxIterations : uint(stepBudget) + 8u) : 0u;
    const float kCoarseScale = max(c.coarseStepScale, 1.0);
    const bool twoPhase = kCoarseScale > 1.0 || adaptiveStep;
    bool fine = !twoPhase; // 切り替えなしなら常に細ステップ
    uint zeroRun = 0u;
    float holdFineUntil = 0.0; // stepModel 1: 当たった粗いステップの終わり。ここを過ぎるまでは粗へ戻さない(雲の中の歩幅 × 6 回が粗いステップより短く、戻すと同じ所を往復する)
    float t = tStart;
    for (uint i = 0u; i < maxIterations; ++i)
    {
        if (t >= tEnd)
        {
            break;
        }
        const float fineStepKm = max(0.003 + (0.06 * min(t, 16.384)) / 16.384, minStepKm);
        const float insideStepKm = min(max(1.0, sqrt(max(t * 1000.0, 0.0)) * 0.08) * 0.001, fineStepKm);
        const float stepKm = CloudMarchStepKm(adaptiveStep ? (fine ? insideStepKm : fineStepKm) : (fine ? fineStepKm : fineStepKm * kCoarseScale), tEnd - t);
        const float sampleT = min(t + stepKm * jitter, tEnd);
        const float3 posKm = origin + dir * sampleT;

        // 空領域判定(2022 p40: dimensional profile のみ)。NDF はステップ長に合わせた mip で読む
        // (地平線帯: 0.3km 級のステップで 31m テクセルを点サンプルすると横縞/ブロック状のノイズ)。
        CloudSample s = ProfileAtLod(c, tex, posKm, CloudNdfLodForStep(c, stepKm) * c.stepLodScale);
        if (s.dimensionalProfile <= kDimensionalProfileThreshold)
        {
            if (fine && twoPhase && ++zeroRun >= kFineZeroRunLimit && t >= holdFineUntil)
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
            holdFineUntil = adaptiveStep ? t + stepKm : 0.0;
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
                if (twoPhase && ++zeroRun >= kFineZeroRunLimit && t >= holdFineUntil)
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
                CirrusLighting(c, tex, posKm.xy, n, cirrus, cosTheta, phasePrimary, phaseSecondary, direct, ambient);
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
                CirrusLighting(c, tex, posKm.xy, n, cirrus, cosTheta, phasePrimary, phaseSecondary, direct, ambient);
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
//      密度を積分して保存する。既定 16 フレームで償却(資料 [2023 p124] は 8 フレーム)(sunGridSliceBegin からのスライスだけ書く)。 ----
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
