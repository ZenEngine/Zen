module "ZnShaders.VolumetricClouds.Common";

// ボリューメトリック雲(Nubis2 "NUBIS EVOLVED" SIGGRAPH 2022 / Nubis3 "Nubis Cubed" SIGGRAPH 2023 の
// Skies / Vertical Profile Model 準拠)。座標系は SkyAtmosphere と同じ「スカイ空間」(惑星中心原点・Z-up・km)。
//
// 資料から取得した式(verbatim):
//   dimensional_profile = vertical_profile * cloud_coverage
//   cloud_density       = saturate(cloud_noise_composite - (1.0 - dimensional_profile))
//   wispy_noise         = lerp(noise.r, noise.g, dimensional_profile)
//   billowy_noise       = lerp(noise.b * 0.3, noise.a * 0.3, pow(dimensional_profile, 0.25))
//   noise_composite     = lerp(wispy_noise, billowy_noise, type)
//   ms_volume           = Remap(dimensional_profile * step, 0.1, 1, 0, 1) * pow(coverage * type, 0.25)
//                         * pow(attenuated_light, msDepthPower) * pow(height_fraction, msHeightPower)
//   ambient_scattering  = pow(1.0 - dimensional_profile, 0.5)
//   Direct = Transmittance * Phase1 + ms_volume * Phase2,  LightEnergy = Direct + Ambient
// NDF(Nubis Data Fields): coverage / bottom type / top type / 高さ変化を 2D マップで持ち、
// 雲頂の高さがサンプルごとに変わる(Horizon の空の多様性の源)。

// 全パス共有の GPU 定数(C++ は各パスの b2 へネストして upload する)。
public struct VolumetricCloudsConstants
{
    // スカイ空間の clip→world 逆行列(列)。SkyAtmosphereConstants と同じ構成。
    public float4 skyInvViewProjCol0;
    public float4 skyInvViewProjCol1;
    public float4 skyInvViewProjCol2;
    public float4 skyInvViewProjCol3;

    public float3 cameraPosKm;      // カメラ位置(スカイ空間 km)
    public float bottomRadiusKm;    // 惑星半径

    public float3 sunDirection;     // 太陽へ向かう方向(スカイ空間・正規化)
    public float cloudBottomKm;     // 雲層の下端高度(地表から km。NDF の min height 基準)

    public float3 sunIlluminance;   // 太陽イルミナンス
    public float cloudTopKm;        // 雲層の上端高度の上限(NDF の高さ変化がここまで持ち上げる)

    public float2 screenResolution;
    public float coverage;          // 全体の雲量バイアス [0,1]
    public float cloudType;         // 雲タイプのバイアス [0,1](0=層雲/wispy 寄り 1=積雲/billowy 寄り)

    public float noiseScale;        // ノイズ合成テクスチャの周波数(1/km)
    public float msDepthPower;      // 多重散乱の深さ項 pow(attenuated_light, p)
    public float msHeightPower;     // 多重散乱の高さ項 pow(height_fraction, p)
    public float extinction;        // 消散係数の最大値(1/km。密度→ステップ不透明度の変換)

    public float ambientStrength;   // 環境光の強さ(太陽イルミナンス比)
    public float phasePrimaryG;     // 一次散乱 HG の g(強い前方)
    public float phaseSecondaryG;   // 二次(多重)散乱 HG の g(広い)
    public float maxMarchKm;        // レイマーチ距離の上限(km)

    public uint stepCount;          // ビューレイの最大反復数
    public uint noiseIndex;         // ノイズ合成 128^3 RGBA8(R/G=wispy 低/高, B/A=billowy 低/高)
    public uint weatherMapIndex;    // NDF 512^2 RGBA8(R=coverage, G=bottomType, B=topType, A=高さ変化)
    public uint depthTextureIndex;  // シーン深度(R32_Float, reverse-Z)

    public uint debugMode;          // 0=通常 2=dimensional profile 3=noise composite 4=density(白黒可視化)
    public uint skyIrradianceShIndex; // 空の放射照度 SH9(raw バッファ SRV)。無効=太陽色フォールバック
    public uint transmittanceLutIndex; // 大気透過率 LUT の SRV(0xFFFFFFFF = 無効 → 透過率 1)
    public float topRadiusKm;       // 大気上端半径(透過率 LUT のパラメータ化に使う)
};

// デバッグ可視化モード(r.VolumetricClouds の値)。
public static const uint kCloudDebugDimensionalProfile = 2;
public static const uint kCloudDebugNoiseComposite = 3;
public static const uint kCloudDebugDensity = 4;

// GlobalRootSignature の静的サンプラ s3 = LinearWrap(ノイズ/NDF はタイル前提。トライリニア)。
public SamplerState gCloudLinearWrapSampler : register(s3);

// レイ方向復元用の逆射影深度(SkyAtmosphere の kSkyRayDirectionDepth と同じ理由)。
public static const float kCloudRayDirectionDepth = 0.00001;

// 空領域判定のしきい値(資料: "Test if this is empty space and exit" を dimensional profile で行う)。
public static const float kDimensionalProfileThreshold = 0.01;

public float3 CloudUnprojectClip(VolumetricCloudsConstants c, float3 clip)
{
    const float4 h = c.skyInvViewProjCol0 * clip.x
                   + c.skyInvViewProjCol1 * clip.y
                   + c.skyInvViewProjCol2 * clip.z
                   + c.skyInvViewProjCol3;
    return h.xyz / h.w;
}

public float Remap(float value, float oldMin, float oldMax, float newMin, float newMax)
{
    return newMin + (saturate((value - oldMin) / (oldMax - oldMin)) * (newMax - newMin));
}

// Henyey-Greenstein 位相関数(NubisEvolved 掲載のコードと同形)。
public float HenyeyGreenstein(float cosTheta, float g)
{
    const float g2 = g * g;
    const float denom = 1.0 + g2 - 2.0 * g * cosTheta;
    const float invSqrt = rsqrt(max(denom, 0.0001));
    return (1.0 - g2) * invSqrt * invSqrt * invSqrt * (1.0 / (4.0 * 3.14159265));
}

// レイと球(中心=原点)の交点。x=近, y=遠。交差しなければ両方 -1。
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

/** 密度サンプルの結果(ライティングが dimensional profile 等を再利用する)。 */
public struct CloudSample
{
    public float density;            // [0,1]
    public float dimensionalProfile; // vertical_profile × coverage
    public float coverage;           // NDF 由来の雲量
    public float type;               // 0=wispy(層雲) 1=billowy(積雲)。高さで bottom/top をブレンド済み
    public float heightFraction;     // NDF の min/max 高さ間の正規化高度 [0,1]
};

// Vertical Profile: NDF の bottom/top type で下端/上端の形を変える高度カーブ。
// (資料はカーブ画像のみのため、描かれた層雲/層積雲/積雲プロファイルのパラメトリック近似。)
public float GetVerticalProfile(float heightFraction, float bottomType, float topType)
{
    // 下端: 実際の積雲の雲底は凝結高度で「平ら」= 急峻に立ち上がる。
    const float bottomWidth = lerp(0.02, 0.08, bottomType);
    const float bottom = saturate(heightFraction / bottomWidth);
    // 上端: type が大きいほど高くまで密度が残る(積雲の塔)。層雲は低い位置で切れる。
    const float topStart = lerp(0.2, 0.8, topType);
    const float top = 1.0 - pow(saturate((heightFraction - topStart) / max(1.0 - topStart, 0.001)),
        lerp(1.6, 2.4, topType));
    return saturate(bottom * top);
}

/**
* NDF(ウェザーマップ)+ Vertical Profile から dimensional profile を得る(ノイズ読みなしの安価版。
* 資料どおり空領域判定はこれだけで行う: coverage 1 read + profile、ノイズは雲の中でだけ読む)。
* posKm はスカイ空間。
*/
public CloudSample SampleCloudProfile(
    VolumetricCloudsConstants c,
    Texture2D<float4> weatherMap,
    float3 posKm)
{
    CloudSample s;
    s.density = 0.0;
    s.dimensionalProfile = 0.0;
    s.coverage = 0.0;
    s.type = 0.0;
    s.heightFraction = 0.0;

    // NDF: R=coverage, G=bottomType, B=topType, A=高さ変化(雲頂を持ち上げる)。
    const float2 ndfUv = posKm.xy * (1.0 / 16.0); // 資料: NDF は 16km × 16km マッピング
    const float4 ndf = weatherMap.SampleLevel(gCloudLinearWrapSampler, ndfUv, 0.0);

    // 雲量: パラメータでバイアス(coverage=0 で雲なし、1 で全面)。
    const float coverage = saturate(Remap(ndf.r, saturate(1.0 - c.coverage), 1.0, 0.0, 1.0));
    if (coverage <= 0.0)
    {
        return s;
    }

    // サンプルごとの雲層: 下端は cloudBottomKm、上端は NDF の高さ変化で cloudTopKm まで持ち上がる
    // (雲底は平ら・雲頂が変化する=実際の雲と Horizon の空の見た目)。
    const float minKm = c.bottomRadiusKm + c.cloudBottomKm;
    const float maxKm = c.bottomRadiusKm + lerp(c.cloudBottomKm + 0.5, c.cloudTopKm, ndf.a);
    const float heightFraction = (length(posKm) - minKm) / max(maxKm - minKm, 0.001);
    if (heightFraction <= 0.0 || heightFraction >= 1.0)
    {
        return s;
    }

    // タイプ: bottom/top を高度でブレンドし、パラメータでバイアス。
    const float type = saturate(lerp(ndf.g, ndf.b, heightFraction) + (c.cloudType * 2.0 - 1.0));

    s.coverage = coverage;
    s.type = type;
    s.heightFraction = heightFraction;
    s.dimensionalProfile = GetVerticalProfile(heightFraction, ndf.g, ndf.b) * coverage;
    return s;
}

/**
* ノイズ合成(Nubis2/3): wispy(R/G)と billowy(B/A)を dimensional profile と type でブレンド。
* 注: 資料(ボクセル法)の billowy には ×0.3 が付くが、あれは voxel 経路の
* pow(…, 0.27) 整形とセットの定数で、Skies の density = sat(composite - (1-dp)) に使うと
* 合成値が 0.3 以下へ潰れて billowy 雲が dp>0.7 の芯でしか出ない。本実装のノイズ分布では
* フルレンジでブレンドする(逸脱点)。
*/
public float SampleNoiseComposite(
    VolumetricCloudsConstants c,
    Texture3D<float4> noiseTex,
    CloudSample s,
    float3 posKm,
    float mipLevel)
{
    const float3 uvw = posKm * c.noiseScale;
    const float4 noise = noiseTex.SampleLevel(gCloudLinearWrapSampler, uvw, mipLevel);

    const float wispyNoise = lerp(noise.r, noise.g, s.dimensionalProfile);
    const float billowyNoise = lerp(noise.b, noise.a, pow(s.dimensionalProfile, 0.25));
    return lerp(wispyNoise, billowyNoise, s.type);
}

/**
* 密度(資料の式そのまま): noise_composite を dimensional profile で「持ち上げ」る。
* mipLevel は距離に応じて上げる(資料準拠。SampleLevel は最大 MIP へ自動クランプ)。
*/
public float SampleCloudDensity(
    VolumetricCloudsConstants c,
    Texture3D<float4> noiseTex,
    inout CloudSample s,
    float3 posKm,
    float mipLevel)
{
    if (s.dimensionalProfile <= kDimensionalProfileThreshold)
    {
        return 0.0;
    }

    const float noiseComposite = SampleNoiseComposite(c, noiseTex, s, posKm, mipLevel);

    // cloud_density = saturate(noise_composite - (1 - dimensional_profile))
    s.density = saturate(noiseComposite - (1.0 - s.dimensionalProfile));
    return s.density;
}
