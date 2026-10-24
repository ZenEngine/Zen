// SPDX-FileCopyrightText: Copyright (c) 2020 Epic Games, Inc.
// SPDX-License-Identifier: MIT

module "ZnShaders.SkyAtmosphere.Common";

// Sky Atmosphere 共通モジュール。
// Hillaire 2020 "A Scalable and Production Ready Sky and Atmosphere Rendering Technique"
// (https://github.com/sebh/UnrealEngineSkyAtmosphere) の HLSL 実装を Zen の Slang/bindless 規約へ移植したもの。
//
// 座標系(スカイ空間):
//   - 惑星中心が原点、+Z が天頂、単位は km。
//   - C++ 側はカメラ位置・各行列をこの空間で供給する(view 行列を Z 方向に +bottomRadiusKm オフセット)。
//   - 深度は Zen 規約の reverse-Z(0 = 遠平面 = ジオメトリ無し)。

// PI は ZnShaders.Core.Math(正典)。本モジュール経由で参照していた LUT パスのため __exported で再公開。
__exported import ZnShaders.Core.Math;

// 惑星表面での自己交差やレンジ外れを避けるための微小オフセット(km)。
public static const float PLANET_RADIUS_OFFSET = 0.01;

public static const uint kInvalidResourceIndex = 0xFFFFFFFF;

// SkyRayMarching push constants の gFlags ビット。C++ 側と一致させること。
public static const uint kSkyFlagFastSky = 1u << 0;              // SkyView LUT で遠景スカイを描く
public static const uint kSkyFlagFastAerialPerspective = 1u << 1; // 3D LUT でエアリアルパースペクティブを描く
public static const uint kSkyFlagRenderSunDisk = 1u << 2;         // 太陽ディスクを描く

// 視線方向の復元に使う reverse-Z 深度。near/depth ≈ 数十 km 相当の遠い点を逆射影して
// カメラとの差分を取ることで、スカイ空間(~6360km)での fp32 丸めによる方向の劣化を避ける。
public static const float kSkyRayDirectionDepth = 0.00001;

// エアリアルパースペクティブ 3D LUT(カメラ錐台ボクセル)。32^3 固定。
public static const float AP_SLICE_COUNT = 32.0;
public static const float AP_KM_PER_SLICE = 4.0;
public static const uint kApVolumeResolution = 32;

public float AerialPerspectiveDepthToSlice(float depth) { return depth * (1.0 / AP_KM_PER_SLICE); }
public float AerialPerspectiveSliceToDepth(float slice) { return slice * AP_KM_PER_SLICE; }

// GlobalRootSignature の静的サンプラ s2 = LinearClamp。
public SamplerState gSkyLinearClampSampler : register(s2);

// 大気散乱の GPU 定数(272B)。各 Sky パスの XxxPassConstants(b2)にネストされ、C++ 側は
// ZenShaderCompiler 生成の .g.h ミラー(SkyAtmosphereConstants)を充填する(手書きミラー禁止)。
// 行列は float4x4 を使わず「列4本」で持つ(行列レイアウトの規約差を排除)。
// C++ の Matrix44f(列優先)をそのまま memcpy すればよい。float3 の後の pad は明示し、
// cbuffer の 16B 行を跨がない float3+スカラのペア構成を保つこと。
public struct SkyAtmosphereConstants
{
    // clip(reverse-Z) → スカイ空間 の逆 view-projection 行列(列0..3)。
    public float4 skyInvViewProjCol0;
    public float4 skyInvViewProjCol1;
    public float4 skyInvViewProjCol2;
    public float4 skyInvViewProjCol3;

    public float3 rayleighScattering;   public float rayleighDensityExpScale;
    public float3 mieScattering;        public float mieDensityExpScale;
    public float3 mieExtinction;        public float miePhaseG;
    public float3 mieAbsorption;        public float bottomRadiusKm;
    public float3 absorptionExtinction; public float topRadiusKm;
    public float3 groundAlbedo;         public float multipleScatteringFactor;

    // オゾン層(吸収のみの媒質)の 2 区間線形密度プロファイル。
    public float absorptionDensity0LayerWidth;
    public float absorptionDensity0ConstantTerm;
    public float absorptionDensity0LinearTerm;
    public float absorptionDensity1ConstantTerm;

    public float3 cameraPosKm;    public float absorptionDensity1LinearTerm; // カメラ位置(スカイ空間)
    public float3 sunDirection;   public float pad0;                         // 太陽へ向かう正規化方向
    public float3 sunIlluminance; public float pad1;

    public float2 rayMarchMinMaxSpp;     // 可変サンプル数の [min, max](例: 4, 14)
    public float2 screenResolution;      // SkyRayMarching のレンダーターゲット解像度
    public float2 transmittanceLutSize;  // 例: 256x64
    public float2 skyViewLutSize;        // 例: 192x108
    public float  multiScatteringLutRes; // 例: 32
    public float3 pad2;
};

// clip 座標 (ndc.xy, depth) を逆 viewProj の列 4 本で逆射影する(スカイと雲が共有)。
// M*v を列×成分の和で計算するため、行列レイアウト規約に依存しない。深度 0(無限遠)は w = 0 = 呼び手が避ける。
public float3 UnprojectClipByColumns(float4 col0, float4 col1, float4 col2, float4 col3, float3 clip)
{
    const float4 h = col0 * clip.x + col1 * clip.y + col2 * clip.z + col3;
    return h.xyz / h.w;
}

// clip 座標 (ndc.xy, depth) をスカイ空間位置へ逆射影する。
public float3 SkyUnprojectClip(SkyAtmosphereConstants c, float3 clip)
{
    return UnprojectClipByColumns(c.skyInvViewProjCol0, c.skyInvViewProjCol1, c.skyInvViewProjCol2, c.skyInvViewProjCol3, clip);
}

// カメラ位置(スカイ空間)を地表より確実に上へクランプして返す。
// 地表高度 ≈0 のカメラは length ≈ bottomRadius となり、全レイが t=0 で地面にヒットして
// 積分区間が消える(空が真っ黒になる)。fp32 の精度(半径 6360km で ε≈0.76m)も考慮し +20m 持ち上げる。
public float3 GetClampedCameraPosKm(SkyAtmosphereConstants c)
{
    const float minHeightKm = c.bottomRadiusKm + 0.02;
    const float len = length(c.cameraPosKm);
    return len < minHeightKm ? c.cameraPosKm * (minHeightKm / max(len, 0.0001)) : c.cameraPosKm;
}

// レイマーチ内部で使う展開済みパラメータ(元実装の AtmosphereParameters と同一)。
public struct AtmosphereParameters
{
    public float BottomRadius;
    public float TopRadius;

    public float RayleighDensityExpScale;
    public float3 RayleighScattering;

    public float MieDensityExpScale;
    public float3 MieScattering;
    public float3 MieExtinction;
    public float3 MieAbsorption;
    public float MiePhaseG;

    public float AbsorptionDensity0LayerWidth;
    public float AbsorptionDensity0ConstantTerm;
    public float AbsorptionDensity0LinearTerm;
    public float AbsorptionDensity1ConstantTerm;
    public float AbsorptionDensity1LinearTerm;
    public float3 AbsorptionExtinction;

    public float3 GroundAlbedo;
};

public AtmosphereParameters GetAtmosphereParameters(SkyAtmosphereConstants c)
{
    AtmosphereParameters p;
    p.BottomRadius = c.bottomRadiusKm;
    p.TopRadius = c.topRadiusKm;

    p.RayleighDensityExpScale = c.rayleighDensityExpScale;
    p.RayleighScattering = c.rayleighScattering;

    p.MieDensityExpScale = c.mieDensityExpScale;
    p.MieScattering = c.mieScattering;
    p.MieExtinction = c.mieExtinction;
    p.MieAbsorption = c.mieAbsorption;
    p.MiePhaseG = c.miePhaseG;

    p.AbsorptionDensity0LayerWidth = c.absorptionDensity0LayerWidth;
    p.AbsorptionDensity0ConstantTerm = c.absorptionDensity0ConstantTerm;
    p.AbsorptionDensity0LinearTerm = c.absorptionDensity0LinearTerm;
    p.AbsorptionDensity1ConstantTerm = c.absorptionDensity1ConstantTerm;
    p.AbsorptionDensity1LinearTerm = c.absorptionDensity1LinearTerm;
    p.AbsorptionExtinction = c.absorptionExtinction;

    p.GroundAlbedo = c.groundAlbedo;
    return p;
}

////////////////////////////////////////////////////////////
// 交差・ユーティリティ
////////////////////////////////////////////////////////////

// r0 から rd 方向のレイと球 (s0, sR) の最近交差距離。交差しなければ -1。
public float RaySphereIntersectNearest(float3 r0, float3 rd, float3 s0, float sR)
{
    float a = dot(rd, rd);
    float3 s0_r0 = r0 - s0;
    float b = 2.0 * dot(rd, s0_r0);
    float c = dot(s0_r0, s0_r0) - (sR * sR);
    float delta = b * b - 4.0 * a * c;
    if (delta < 0.0 || a == 0.0)
    {
        return -1.0;
    }
    float sol0 = (-b - sqrt(delta)) / (2.0 * a);
    float sol1 = (-b + sqrt(delta)) / (2.0 * a);
    if (sol0 < 0.0 && sol1 < 0.0)
    {
        return -1.0;
    }
    if (sol0 < 0.0)
    {
        return max(0.0, sol1);
    }
    else if (sol1 < 0.0)
    {
        return max(0.0, sol0);
    }
    return max(0.0, min(sol0, sol1));
}

public float Mean(float3 v)
{
    return dot(v, float3(1.0 / 3.0, 1.0 / 3.0, 1.0 / 3.0));
}

// 大気圏外から開始する場合、開始点を大気上端まで移動する。大気と交差しなければ false。
public bool MoveToTopAtmosphere(inout float3 worldPos, float3 worldDir, float atmosphereTopRadius)
{
    float viewHeight = length(worldPos);
    if (viewHeight > atmosphereTopRadius)
    {
        float tTop = RaySphereIntersectNearest(worldPos, worldDir, float3(0.0, 0.0, 0.0), atmosphereTopRadius);
        if (tTop >= 0.0)
        {
            float3 upVector = worldPos / viewHeight;
            float3 upOffset = upVector * -PLANET_RADIUS_OFFSET;
            worldPos = worldPos + worldDir * tTop + upOffset;
        }
        else
        {
            return false;
        }
    }
    return true;
}

////////////////////////////////////////////////////////////
// LUT パラメータ変換
////////////////////////////////////////////////////////////

// テクセル中心へ寄せる補正(Bruneton 2017 のサブテクセルマッピング)。
public float FromUnitToSubUvs(float u, float resolution) { return (u + 0.5 / resolution) * (resolution / (resolution + 1.0)); }
public float FromSubUvsToUnit(float u, float resolution) { return (u - 0.5 / resolution) * (resolution / (resolution - 1.0)); }

// 半径だけ渡す版(AtmosphereParameters を持たない外部モジュール = 雲などが透過率 LUT を引くための正典)。
public void TransmittanceLutUvFromRadii(float bottomRadius, float topRadius, float viewHeight, float viewZenithCosAngle, out float2 uv)
{
    float H = sqrt(max(0.0, topRadius * topRadius - bottomRadius * bottomRadius));
    float rho = sqrt(max(0.0, viewHeight * viewHeight - bottomRadius * bottomRadius));

    float discriminant = viewHeight * viewHeight * (viewZenithCosAngle * viewZenithCosAngle - 1.0) + topRadius * topRadius;
    float d = max(0.0, (-viewHeight * viewZenithCosAngle + sqrt(discriminant))); // 大気上端までの距離

    float dMin = topRadius - viewHeight;
    float dMax = rho + H;
    float xMu = (d - dMin) / (dMax - dMin);
    float xR = rho / H;

    uv = float2(xMu, xR);
}

public void LutTransmittanceParamsToUv(AtmosphereParameters atmosphere, float viewHeight, float viewZenithCosAngle, out float2 uv)
{
    TransmittanceLutUvFromRadii(atmosphere.BottomRadius, atmosphere.TopRadius, viewHeight, viewZenithCosAngle, uv);
}

public void UvToLutTransmittanceParams(AtmosphereParameters atmosphere, out float viewHeight, out float viewZenithCosAngle, float2 uv)
{
    float xMu = uv.x;
    float xR = uv.y;

    float H = sqrt(atmosphere.TopRadius * atmosphere.TopRadius - atmosphere.BottomRadius * atmosphere.BottomRadius);
    float rho = H * xR;
    viewHeight = sqrt(rho * rho + atmosphere.BottomRadius * atmosphere.BottomRadius);

    float dMin = atmosphere.TopRadius - viewHeight;
    float dMax = rho + H;
    float d = dMin + xMu * (dMax - dMin);
    viewZenithCosAngle = d == 0.0 ? 1.0 : (H * H - rho * rho - d * d) / (2.0 * viewHeight * d);
    viewZenithCosAngle = clamp(viewZenithCosAngle, -1.0, 1.0);
}

// 天頂-地平線の非線形マッピング(地平線付近に解像度を集める)。
static const bool kNonLinearSkyViewLut = true;

public void UvToSkyViewLutParams(AtmosphereParameters atmosphere, out float viewZenithCosAngle, out float lightViewCosAngle, float viewHeight, float2 uv, float2 lutSize)
{
    // 有効サブテクセル範囲へ制限(天頂の微分が見えてしまう問題の回避)。
    uv = float2(FromSubUvsToUnit(uv.x, lutSize.x), FromSubUvsToUnit(uv.y, lutSize.y));

    float vHorizon = sqrt(viewHeight * viewHeight - atmosphere.BottomRadius * atmosphere.BottomRadius);
    float cosBeta = vHorizon / viewHeight; // 地表-地平線角の cos
    float beta = acos(cosBeta);
    float zenithHorizonAngle = PI - beta;

    if (uv.y < 0.5)
    {
        float coord = 2.0 * uv.y;
        coord = 1.0 - coord;
        if (kNonLinearSkyViewLut)
        {
            coord *= coord;
        }
        coord = 1.0 - coord;
        viewZenithCosAngle = cos(zenithHorizonAngle * coord);
    }
    else
    {
        float coord = uv.y * 2.0 - 1.0;
        if (kNonLinearSkyViewLut)
        {
            coord *= coord;
        }
        viewZenithCosAngle = cos(zenithHorizonAngle + beta * coord);
    }

    float coord = uv.x;
    coord *= coord;
    lightViewCosAngle = -(coord * 2.0 - 1.0);
}

public void SkyViewLutParamsToUv(AtmosphereParameters atmosphere, bool intersectGround, float viewZenithCosAngle, float lightViewCosAngle, float viewHeight, out float2 uv, float2 lutSize)
{
    float vHorizon = sqrt(viewHeight * viewHeight - atmosphere.BottomRadius * atmosphere.BottomRadius);
    float cosBeta = vHorizon / viewHeight;
    float beta = acos(cosBeta);
    float zenithHorizonAngle = PI - beta;

    if (!intersectGround)
    {
        // saturate: 地平線ぎわの fp32 誤差で負になり sqrt が NaN になるのを防ぐ。
        float coord = saturate(acos(viewZenithCosAngle) / zenithHorizonAngle);
        coord = 1.0 - coord;
        if (kNonLinearSkyViewLut)
        {
            coord = sqrt(coord);
        }
        coord = 1.0 - coord;
        uv.y = coord * 0.5;
    }
    else
    {
        float coord = saturate((acos(viewZenithCosAngle) - zenithHorizonAngle) / beta);
        if (kNonLinearSkyViewLut)
        {
            coord = sqrt(coord);
        }
        uv.y = coord * 0.5 + 0.5;
    }

    {
        float coord = -lightViewCosAngle * 0.5 + 0.5;
        coord = sqrt(coord);
        uv.x = coord;
    }

    uv = float2(FromUnitToSubUvs(uv.x, lutSize.x), FromUnitToSubUvs(uv.y, lutSize.y));
}

////////////////////////////////////////////////////////////
// 媒質サンプリング
////////////////////////////////////////////////////////////

public float3 GetAlbedo(float3 scattering, float3 extinction)
{
    return scattering / max(0.001, extinction);
}

// 長さ dt の区間で透過率を掛けながら積もる量 ∫0^dt e^(-σt) dt = (1 - e^(-σ dt)) / σ(Frostbite, slide 28 の区間積分)。
// σ dt が小さいときは級数 dt (1 - σ dt / 2) を使う: 消散係数 0 の大気(真空)で 0/0 = NaN になり、
// 大気遠近を通じて画面全体が NaN(黒)になっていた。極小の σ で 1 - e^(-σ dt) が桁落ちするのも避ける。
public float3 SegmentIntegral(float3 extinction, float3 segmentTransmittance, float dt)
{
    const float3 opticalDepth = extinction * dt;
    const float3 series = dt * (1.0 - 0.5 * opticalDepth);
    const float3 exact = (1.0 - segmentTransmittance) / max(extinction, 1.0e-30);
    return select(opticalDepth < 1.0e-3, series, exact);
}

public struct MediumSampleRGB
{
    public float3 scattering;
    public float3 absorption;
    public float3 extinction;

    public float3 scatteringMie;
    public float3 absorptionMie;
    public float3 extinctionMie;

    public float3 scatteringRay;
    public float3 absorptionRay;
    public float3 extinctionRay;

    public float3 scatteringOzo;
    public float3 absorptionOzo;
    public float3 extinctionOzo;

    public float3 albedo;
};

public MediumSampleRGB SampleMediumRGB(float3 worldPos, AtmosphereParameters atmosphere)
{
    const float viewHeight = length(worldPos) - atmosphere.BottomRadius;

    const float densityMie = exp(atmosphere.MieDensityExpScale * viewHeight);
    const float densityRay = exp(atmosphere.RayleighDensityExpScale * viewHeight);
    const float densityOzo = saturate(viewHeight < atmosphere.AbsorptionDensity0LayerWidth ?
        atmosphere.AbsorptionDensity0LinearTerm * viewHeight + atmosphere.AbsorptionDensity0ConstantTerm :
        atmosphere.AbsorptionDensity1LinearTerm * viewHeight + atmosphere.AbsorptionDensity1ConstantTerm);

    MediumSampleRGB s;

    s.scatteringMie = densityMie * atmosphere.MieScattering;
    s.absorptionMie = densityMie * atmosphere.MieAbsorption;
    s.extinctionMie = densityMie * atmosphere.MieExtinction;

    s.scatteringRay = densityRay * atmosphere.RayleighScattering;
    s.absorptionRay = 0.0;
    s.extinctionRay = s.scatteringRay + s.absorptionRay;

    s.scatteringOzo = 0.0;
    s.absorptionOzo = densityOzo * atmosphere.AbsorptionExtinction;
    s.extinctionOzo = s.scatteringOzo + s.absorptionOzo;

    s.scattering = s.scatteringMie + s.scatteringRay + s.scatteringOzo;
    s.absorption = s.absorptionMie + s.absorptionRay + s.absorptionOzo;
    s.extinction = s.extinctionMie + s.extinctionRay + s.extinctionOzo;
    s.albedo = GetAlbedo(s.scattering, s.extinction);

    return s;
}

////////////////////////////////////////////////////////////
// 位相関数
////////////////////////////////////////////////////////////

public float RayleighPhase(float cosTheta)
{
    float factor = 3.0 / (16.0 * PI);
    return factor * (1.0 + cosTheta * cosTheta);
}

public float CornetteShanksMiePhaseFunction(float g, float cosTheta)
{
    float k = 3.0 / (8.0 * PI) * (1.0 - g * g) / (2.0 + g * g);
    return k * (1.0 + cosTheta * cosTheta) / pow(1.0 + g * g - 2.0 * g * -cosTheta, 1.5);
}

public float HgPhase(float g, float cosTheta)
{
    // 元実装の USE_CornetteShanks 有効時と同じ。
    return CornetteShanksMiePhaseFunction(g, cosTheta);
}

public float UniformPhase()
{
    return 1.0 / (4.0 * PI);
}

////////////////////////////////////////////////////////////
// LUT 読み出し
////////////////////////////////////////////////////////////

public float3 GetMultipleScattering(AtmosphereParameters atmosphere, float multiScatteringLutRes, uint multiScatLutIndex, float3 worldPos, float viewZenithCosAngle)
{
    float2 uv = saturate(float2(viewZenithCosAngle * 0.5 + 0.5, (length(worldPos) - atmosphere.BottomRadius) / (atmosphere.TopRadius - atmosphere.BottomRadius)));
    uv = float2(FromUnitToSubUvs(uv.x, multiScatteringLutRes), FromUnitToSubUvs(uv.y, multiScatteringLutRes));

    DescriptorHandle<Texture2D<float4>> handle = (DescriptorHandle<Texture2D<float4>>)multiScatLutIndex;
    Texture2D<float4> multiScatLut = handle;
    return multiScatLut.SampleLevel(gSkyLinearClampSampler, uv, 0).rgb;
}

// 太陽ディスク。太陽方向を向いていて惑星に遮られていなければ輝度[cd/m²]を返す。
// 物理: ディスク輝度 = 太陽照度[lux] / ディスク立体角 × **視線方向の大気透過率**。
// 透過率を掛けないとディスクだけ大気外の白さのまま残り、日没時に周囲の空(減衰済み)と
// 不一致になる。照度(sunIlluminance)を変えても空・地表と同じスケールで連動する
// (パストレーサの sunRadiance = intensity/solidAngle と一致)。sunIlluminance は
// バインダのプリ露出済み値なので、内部レンジ(FP16)に収まる。
public float3 GetSunLuminance(float3 worldPos, float3 worldDir, float3 sunDirection,
    AtmosphereParameters atmosphere, float3 sunIlluminance, Texture2D<float4> transmittanceLut)
{
    const float cosDiskHalfAngle = cos(0.5 * 0.505 * PI / 180.0); // ディスク半頂角 = 0.5 × 視直径 0.505°
    if (dot(worldDir, sunDirection) > cosDiskHalfAngle)
    {
        float t = RaySphereIntersectNearest(worldPos, worldDir, float3(0.0, 0.0, 0.0), atmosphere.BottomRadius);
        if (t < 0.0) // 惑星と交差しない
        {
            const float viewHeight = max(length(worldPos), atmosphere.BottomRadius + 1.0e-4);
            const float viewZenithCosAngle = dot(worldDir, worldPos / max(length(worldPos), 1.0e-6));
            float2 uv;
            LutTransmittanceParamsToUv(atmosphere, viewHeight, viewZenithCosAngle, uv);
            const float3 transmittance = transmittanceLut.SampleLevel(gSkyLinearClampSampler, uv, 0).rgb;
            const float diskSolidAngle = 2.0 * PI * (1.0 - cosDiskHalfAngle); // Ω = 2π(1-cosθ)
            return transmittance * sunIlluminance / max(diskSolidAngle, 1e-6);
        }
    }
    return 0;
}

////////////////////////////////////////////////////////////
// レイマーチ積分
////////////////////////////////////////////////////////////

public struct SingleScatteringResult
{
    public float3 L;             // 散乱光(輝度)
    public float3 opticalDepth;  // 光学的深度
    public float3 transmittance; // 透過率 [0,1]
    public float3 multiScatAs1;  // 多重散乱伝達関数(f_ms)
};

public struct SkyIntegrationSettings
{
    public bool ground;              // 地表バウンス光を加算する
    public float sampleCountIni;     // 固定サンプル数(variableSampleCount = false 時)
    public bool variableSampleCount; // 距離に応じてサンプル数を rayMarchMinMaxSpp で可変にする
    public bool mieRayPhase;         // Mie/Rayleigh 位相関数を使う(false なら等方)
    public float tMaxMax;            // マーチ距離の上限(km)。深度クランプは呼び出し側でこれに畳む
    public float3 globalL;           // 太陽イルミナンス(LUT 伝達関数構築時は 1)
    public uint multiScatLutIndex;   // 多重散乱 LUT の SRV。kInvalidResourceIndex で無効
    public float2 rayMarchMinMaxSpp;
    public float multiScatteringLutRes;
};

// 透過率 LUT 生成用: 光学的深度のみを積分する軽量版。
public float3 IntegrateOpticalDepth(float3 worldPos, float3 worldDir, AtmosphereParameters atmosphere, float sampleCount)
{
    const float3 earthO = float3(0.0, 0.0, 0.0);
    float tBottom = RaySphereIntersectNearest(worldPos, worldDir, earthO, atmosphere.BottomRadius);
    float tTop = RaySphereIntersectNearest(worldPos, worldDir, earthO, atmosphere.TopRadius);
    float tMax = 0.0;
    if (tBottom < 0.0)
    {
        if (tTop < 0.0)
        {
            return 0.0; // 大気とも惑星とも交差しない
        }
        tMax = tTop;
    }
    else
    {
        if (tTop > 0.0)
        {
            tMax = min(tTop, tBottom);
        }
    }

    float3 opticalDepth = 0.0;
    float t = 0.0;
    const float sampleSegmentT = 0.3;
    for (float s = 0.0; s < sampleCount; s += 1.0)
    {
        float newT = tMax * (s + sampleSegmentT) / sampleCount;
        float dt = newT - t;
        t = newT;
        MediumSampleRGB medium = SampleMediumRGB(worldPos + t * worldDir, atmosphere);
        opticalDepth += medium.extinction * dt;
    }
    return opticalDepth;
}

public SingleScatteringResult IntegrateScatteredLuminance(
    float3 worldPos, float3 worldDir, float3 sunDir, AtmosphereParameters atmosphere,
    Texture2D<float4> transmittanceLut, SkyIntegrationSettings settings)
{
    SingleScatteringResult result;
    result.L = 0.0;
    result.opticalDepth = 0.0;
    result.transmittance = 1.0;
    result.multiScatAs1 = 0.0;

    // 大気/惑星との次の交差を求める。
    const float3 earthO = float3(0.0, 0.0, 0.0);
    float tBottom = RaySphereIntersectNearest(worldPos, worldDir, earthO, atmosphere.BottomRadius);
    float tTop = RaySphereIntersectNearest(worldPos, worldDir, earthO, atmosphere.TopRadius);
    float tMax = 0.0;
    if (tBottom < 0.0)
    {
        if (tTop < 0.0)
        {
            return result; // どちらとも交差しない
        }
        else
        {
            tMax = tTop;
        }
    }
    else
    {
        if (tTop > 0.0)
        {
            tMax = min(tTop, tBottom);
        }
    }
    tMax = min(tMax, settings.tMaxMax);

    // サンプル数(可変時は距離に応じて増やし、非線形分布でアーティファクトを抑える)。
    float sampleCount = settings.sampleCountIni;
    float sampleCountFloor = settings.sampleCountIni;
    float tMaxFloor = tMax;
    if (settings.variableSampleCount)
    {
        sampleCount = lerp(settings.rayMarchMinMaxSpp.x, settings.rayMarchMinMaxSpp.y, saturate(tMax * 0.01));
        sampleCountFloor = floor(sampleCount);
        tMaxFloor = tMax * sampleCountFloor / sampleCount; // 最後の丸ごと 1 ステップ分に tMax を再スケール
    }
    float dt = tMax / sampleCount;

    // 位相関数。
    const float uniformPhase = 1.0 / (4.0 * PI);
    const float3 wi = sunDir;
    const float3 wo = worldDir;
    float cosTheta = dot(wi, wo);
    float miePhaseValue = HgPhase(atmosphere.MiePhaseG, -cosTheta); // worldDir は入射方向なので負号
    float rayleighPhaseValue = RayleighPhase(cosTheta);

    float3 globalL = settings.globalL;

    // レイマーチ本体。
    float3 L = 0.0;
    float3 throughput = 1.0;
    float3 opticalDepth = 0.0;
    float t = 0.0;
    const float sampleSegmentT = 0.3;
    for (float s = 0.0; s < sampleCount; s += 1.0)
    {
        if (settings.variableSampleCount)
        {
            float t0 = s / sampleCountFloor;
            float t1 = (s + 1.0) / sampleCountFloor;
            // レンジ内の非線形サンプル分布。
            t0 = t0 * t0;
            t1 = t1 * t1;
            t0 = tMaxFloor * t0;
            if (t1 > 1.0)
            {
                t1 = tMax;
            }
            else
            {
                t1 = tMaxFloor * t1;
            }
            t = t0 + (t1 - t0) * sampleSegmentT;
            dt = t1 - t0;
        }
        else
        {
            // 正確な差分。多重散乱の精度に重要。
            float newT = tMax * (s + sampleSegmentT) / sampleCount;
            dt = newT - t;
            t = newT;
        }
        float3 p = worldPos + t * worldDir;

        MediumSampleRGB medium = SampleMediumRGB(p, atmosphere);
        const float3 sampleOpticalDepth = medium.extinction * dt;
        const float3 sampleTransmittance = exp(-sampleOpticalDepth);
        opticalDepth += sampleOpticalDepth;

        float pHeight = length(p);
        const float3 upVector = p / pHeight;
        float sunZenithCosAngle = dot(sunDir, upVector);
        float2 uv;
        LutTransmittanceParamsToUv(atmosphere, pHeight, sunZenithCosAngle, uv);
        float3 transmittanceToSun = transmittanceLut.SampleLevel(gSkyLinearClampSampler, uv, 0).rgb;

        float3 phaseTimesScattering;
        if (settings.mieRayPhase)
        {
            phaseTimesScattering = medium.scatteringMie * miePhaseValue + medium.scatteringRay * rayleighPhaseValue;
        }
        else
        {
            phaseTimesScattering = medium.scattering * uniformPhase;
        }

        // 地球の影。
        float tEarth = RaySphereIntersectNearest(p, sunDir, earthO + PLANET_RADIUS_OFFSET * upVector, atmosphere.BottomRadius);
        float earthShadow = tEarth >= 0.0 ? 0.0 : 1.0;

        // 多重散乱の近似(専用 LUT からのデュアルスキャッタリング)。
        float3 multiScatteredLuminance = 0.0;
        if (settings.multiScatLutIndex != kInvalidResourceIndex)
        {
            multiScatteredLuminance = GetMultipleScattering(atmosphere, settings.multiScatteringLutRes, settings.multiScatLutIndex, p, sunZenithCosAngle);
        }

        float3 S = globalL * (earthShadow * transmittanceToSun * phaseTimesScattering + multiScatteredLuminance * medium.scattering);

        // 多重散乱伝達関数。等方位相 1/(4π) の球面積分が 1 になる想定で蓄積する。
        // 解析的な区間積分(Frostbite, slide 28)で級数の発散を避ける。
        const float3 segment = SegmentIntegral(medium.extinction, sampleTransmittance, dt);
        float3 ms = medium.scattering * 1;
        float3 msInt = ms * segment;
        result.multiScatAs1 += throughput * msInt;

        // 散乱の区間積分(Frostbite, slide 28)。前ステップまでの透過率も乗る。
        float3 sInt = S * segment;
        L += throughput * sInt;
        throughput *= sampleTransmittance;
    }

    if (settings.ground && tMax == tBottom && tBottom > 0.0)
    {
        // 地表で反射した光。
        float3 p = worldPos + tBottom * worldDir;
        float pHeight = length(p);

        const float3 upVector = p / pHeight;
        float sunZenithCosAngle = dot(sunDir, upVector);
        float2 uv;
        LutTransmittanceParamsToUv(atmosphere, pHeight, sunZenithCosAngle, uv);
        float3 transmittanceToSun = transmittanceLut.SampleLevel(gSkyLinearClampSampler, uv, 0).rgb;

        const float ndotl = saturate(dot(normalize(upVector), normalize(sunDir)));
        L += globalL * transmittanceToSun * throughput * ndotl * atmosphere.GroundAlbedo / PI;
    }

    result.L = L;
    result.opticalDepth = opticalDepth;
    result.transmittance = throughput;
    return result;
}
