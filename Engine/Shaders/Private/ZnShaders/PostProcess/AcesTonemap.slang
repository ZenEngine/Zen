// ACES 2.0 出力変換(Output Transform)の GPU 実装。SDR・表示ガマット Rec.709/D65・ピーク 100 nits。
//
// 手順(C++ の Aces2OutputTransform.cpp と 1:1。あちらが表を作り、ここは表を引いて評価するだけ):
//   シーンリニア Rec.709 → Hellwig CAM の JMh → J にトーンスケール(Daniele Evo)
//   → クロマ圧縮(到達ガマット AP1 の境界 M が上限)→ ガマット圧縮(表示カスプへ向けた M 圧縮)
//   → JMh → 表示リニア Rec.709(1.0 = ピーク)。sRGB OETF は含まない(呼び出し側)。
//
// パラメータは C++ が生成した raw バッファ([Aces2Params][Aces2HueEntry × 363])。**レイアウトは C++
// (aces2::GpuParams/HueEntry)の手書きミラー**(全メンバ 16B 単位。static_assert で固定)。本モジュールは
// 純関数のみ(リソース非依存): 表は IAces2HueTable 越しに読むので、実行時は raw バッファ(Tonemap.slang)、
// 単体テスト(Slang CPU ターゲット・RendererTests)はフラット IO バッファを差して同じコードを検証できる。
//
// 移植元: OpenColorIO ACES2(BSD-3-Clause, Copyright Contributors to the OpenColorIO Project)。
// 純関数(露出は事前適用)なので、将来の 3D LUT ベイクはこの関数を焼くだけ。
module "ZnShaders.PostProcess.AcesTonemap";

// ---- パラメータ(C++ ミラー)。 ----
public struct Aces2Params
{
    public float4 inRgbToCam16[3];  // 入力: シーンリニア Rec.709 → CAM16 LMS(適応・スケール込み)。行 3 本
    public float4 inConeToAab[3];   // 入力: 錐体応答 → Aab
    public float4 outAabToCone[3];  // 出力: Aab → 錐体応答
    public float4 outCam16ToRgb[3]; // 出力: CAM16 LMS → 表示リニア Rec.709
    public float4 cam;              // { F_L_n, cz, 1/cz, A_w_J }
    public float4 tone;             // { g, t_1, s_2, m_2 }
    public float4 shared;           // { limit_J_max, model_gamma_inv, 1/A_w_J, n_r }
    public float4 chroma;           // { sat, sat_thr, compr, chroma_compress_scale }
    public float4 gamut;            // { mid_J, focus_dist, lower_hull_gamma_inv, 0 }
    public int4 hueSearch;          // { 探索範囲下限, 上限, 0, 0 }
};
public static const uint kAces2ParamsBytes = 16 * 18;

public struct Aces2HueEntry
{
    public float hue;         // このエントリの色相(度)。不等間隔
    public float cuspJ;       // 表示ガマットのカスプ J
    public float cuspM;       // 表示ガマットのカスプ M
    public float gammaTopInv; // 上側凸包ガンマの逆数
    public float reachM;      // 到達ガマット境界 M(均等 1° グリッド。hue とは別グリッド)
    public float pad0;
    public float pad1;
    public float pad2;
};
public static const uint kAces2HueEntryBytes = 32;
public static const uint kAces2HueTableSize = 363; // 360 + 下ラップ 1 + 上ラップ 2
static const uint kFirstNominal = 1;
static const uint kLowerWrap = 0;
static const uint kUpperWrap = kFirstNominal + 360;

/** 色相表の読み口。実行時は raw バッファ(Tonemap.slang の Aces2RawHueTable)、テストはフラット IO バッファ。 */
public interface IAces2HueTable
{
    Aces2HueEntry Load(uint index);
};

// ---- 定数(移植元 Common.h)。 ----
static const float kHueLimit = 360.0;
static const float kJScale = 100.0;
static const float kCamNlOffset = 0.2713 * 100.0;
static const float kSmoothCusps = 0.12;
static const float kCuspMidBlend = 1.3;
static const float kFocusGainBlend = 0.3;
static const float kCompressionThreshold = 0.75;

float3 MulRows(float4 r0, float4 r1, float4 r2, float3 v)
{
    return float3(dot(r0.xyz, v), dot(r1.xyz, v), dot(r2.xyz, v));
}

// ---- CAM。 ----
float CompressFwdAbs(float Rc)
{
    const float F_L_Y = pow(Rc, 0.42);
    return F_L_Y / (kCamNlOffset + F_L_Y);
}
float CompressInvAbs(float Ra)
{
    const float Ra_lim = min(Ra, 0.99);
    const float F_L_Y = (kCamNlOffset * Ra_lim) / (1.0 - Ra_lim);
    return pow(F_L_Y, 1.0 / 0.42);
}
float3 CompressFwd(float3 v) { return sign(v) * float3(CompressFwdAbs(abs(v.x)), CompressFwdAbs(abs(v.y)), CompressFwdAbs(abs(v.z))); }
float3 CompressInv(float3 v) { return sign(v) * float3(CompressInvAbs(abs(v.x)), CompressInvAbs(abs(v.y)), CompressInvAbs(abs(v.z))); }

float AchromaticToJ(float A, float cz) { return kJScale * pow(A, cz); }
float JToAchromatic(float J, float inv_cz) { return pow(J * (1.0 / kJScale), inv_cz); }
float AToY(float A, Aces2Params p) { return CompressInvAbs(p.cam.w * A) / p.cam.x; }
float YToJAbs(float absY, Aces2Params p)
{
    const float Ra = CompressFwdAbs(absY * p.cam.x);
    return AchromaticToJ(Ra * p.shared.z, p.cam.y);
}

float3 RgbToAab(float3 rgb, Aces2Params p)
{
    const float3 rgb_m = MulRows(p.inRgbToCam16[0], p.inRgbToCam16[1], p.inRgbToCam16[2], rgb);
    const float3 rgb_a = CompressFwd(rgb_m);
    return MulRows(p.inConeToAab[0], p.inConeToAab[1], p.inConeToAab[2], rgb_a);
}
float3 AabToJMh(float3 Aab, Aces2Params p)
{
    if (Aab.x <= 0.0) { return float3(0.0, 0.0, 0.0); }
    const float J = AchromaticToJ(Aab.x, p.cam.y);
    const float M = sqrt(Aab.y * Aab.y + Aab.z * Aab.z);
    float h = degrees(atan2(Aab.z, Aab.y));
    h = h < 0.0 ? h + kHueLimit : h;
    return float3(J, M, h);
}
float3 AabToRgbOut(float3 Aab, Aces2Params p)
{
    const float3 rgb_a = MulRows(p.outAabToCone[0], p.outAabToCone[1], p.outAabToCone[2], Aab);
    const float3 rgb_m = CompressInv(rgb_a);
    return MulRows(p.outCam16ToRgb[0], p.outCam16ToRgb[1], p.outCam16ToRgb[2], rgb_m);
}

// ---- トーンスケール(Daniele Evo)。Y は nits スケール(シーン 1.0 = 100)。 ----
float ToneScaleFwd(float Y_in, Aces2Params p)
{
    const float f = p.tone.w * pow(Y_in / (Y_in + p.tone.z), p.tone.x);
    return max(0.0, f * f / (f + p.tone.y)) * p.shared.w;
}
float ToneScaleAToJ(float A, Aces2Params p)
{
    const float Y_out = ToneScaleFwd(AToY(A, p), p);
    const float J = YToJAbs(Y_out, p);
    return A < 0.0 ? -J : J;
}

// ---- クロマ圧縮。 ----
float ChromaCompressNorm(float cos_hr1, float sin_hr1, float scale)
{
    const float cos_hr2 = 2.0 * cos_hr1 * cos_hr1 - 1.0;
    const float sin_hr2 = 2.0 * cos_hr1 * sin_hr1;
    const float cos_hr3 = 4.0 * cos_hr1 * cos_hr1 * cos_hr1 - 3.0 * cos_hr1;
    const float sin_hr3 = 3.0 * sin_hr1 - 4.0 * sin_hr1 * sin_hr1 * sin_hr1;
    const float M = 11.34072 * cos_hr1 + 16.46899 * cos_hr2 + 7.88380 * cos_hr3
        + 14.66441 * sin_hr1 - 6.37224 * sin_hr2 + 9.19364 * sin_hr3 + 77.12896;
    return M * scale;
}

float ToeFwd(float x, float limit, float k1_in, float k2_in)
{
    if (x > limit) { return x; }
    const float k2 = max(k2_in, 0.001);
    const float k1 = sqrt(k1_in * k1_in + k2 * k2);
    const float k3 = (limit + k1) / (limit + k2);
    const float minus_b = k3 * x - k1;
    const float minus_ac = k2 * k3 * x;
    return 0.5 * (minus_b + sqrt(minus_b * minus_b + 4.0 * minus_ac));
}

float ChromaCompressFwd(float J, float M, float J_ts, float Mnorm, float reachMaxM, Aces2Params p)
{
    if (M == 0.0) { return M; }
    const float limit_J_max = p.shared.x;
    const float model_gamma_inv = p.shared.y;
    const float nJ = J_ts / limit_J_max;
    const float snJ = max(0.0, 1.0 - nJ);
    const float limit = pow(nJ, model_gamma_inv) * reachMaxM / Mnorm;
    float M_cp = M * pow(J_ts / J, model_gamma_inv);
    M_cp = M_cp / Mnorm;
    M_cp = limit - ToeFwd(limit - M_cp, limit - 0.001, snJ * p.chroma.x, sqrt(nJ * nJ + p.chroma.y));
    M_cp = ToeFwd(M_cp, limit, nJ * p.chroma.z, snJ);
    return M_cp * Mnorm;
}

// ---- ガマット圧縮。 ----
float GetFocusGain(float J, float analyticalThreshold, float limit_J_max, float focus_dist)
{
    float gain = limit_J_max * focus_dist;
    if (J > analyticalThreshold)
    {
        float adj = log10((limit_J_max - analyticalThreshold) / max(0.0001, limit_J_max - J));
        adj = adj * adj + 1.0;
        gain *= adj;
    }
    return gain;
}

float SolveJIntersect(float J, float M, float focusJ, float maxJ, float slope_gain)
{
    const float M_scaled = M / slope_gain;
    const float a = M_scaled / focusJ;
    if (J < focusJ)
    {
        const float b = 1.0 - M_scaled;
        const float c = -J;
        const float root = sqrt(b * b - 4.0 * a * c);
        return -2.0 * c / (b + root);
    }
    const float b = -(1.0 + M_scaled + maxJ * a);
    const float c = maxJ * M_scaled + J;
    const float root = sqrt(b * b - 4.0 * a * c);
    return -2.0 * c / (b - root);
}

float SminScaled(float a, float b, float scaleReference)
{
    const float s = kSmoothCusps * scaleReference;
    const float h = max(s - abs(a - b), 0.0) / s;
    return min(a, b) - h * h * h * s * (1.0 / 6.0);
}

float CompressionVectorSlope(float intersectJ, float focusJ, float limitJmax, float slope_gain)
{
    const float dir = (intersectJ < focusJ) ? intersectJ : (limitJmax - intersectJ);
    return dir * (intersectJ - focusJ) / (focusJ * slope_gain);
}

float EstimateLineBoundaryIntersectionM(float J_axis_intersect, float slope, float inv_gamma, float J_max, float M_max, float J_ref)
{
    const float shifted = J_ref * pow(J_axis_intersect / J_ref, inv_gamma);
    return shifted * M_max / (J_max - slope * M_max);
}

float FindGamutBoundaryIntersection(float2 JMcusp, float J_max, float gamma_top_inv, float gamma_bottom_inv,
    float J_intersect_source, float slope, float J_intersect_cusp)
{
    const float M_lower = EstimateLineBoundaryIntersectionM(J_intersect_source, slope, gamma_bottom_inv, JMcusp.x, JMcusp.y, J_intersect_cusp);
    const float M_upper = EstimateLineBoundaryIntersectionM(J_max - J_intersect_source, -slope, gamma_top_inv,
        J_max - JMcusp.x, JMcusp.y, J_max - J_intersect_cusp);
    return SminScaled(M_lower, M_upper, JMcusp.y);
}

float RemapMFwd(float M, float gamutBoundaryM, float reachBoundaryM)
{
    const float proportion = max(gamutBoundaryM / reachBoundaryM, kCompressionThreshold);
    const float threshold = proportion * gamutBoundaryM;
    if (M <= threshold || proportion >= 1.0) { return M; }
    const float mOff = M - threshold;
    const float gamutOff = gamutBoundaryM - threshold;
    const float reachOff = reachBoundaryM - threshold;
    const float scale = reachOff / ((reachOff / gamutOff) - 1.0);
    const float nd = mOff / scale;
    return threshold + scale * nd / (1.0 + nd);
}

// 色相 h を含む表区間の上側インデックスを返す(表の色相は不等間隔 → 均等格子の推定位置周辺を二分探索)。
uint LookupHueInterval<T : IAces2HueTable>(float h, Aces2Params p, T table)
{
    uint i = kFirstNominal + uint(h);
    uint i_lo = uint(max(int(kLowerWrap), int(i) + p.hueSearch.x));
    uint i_hi = uint(min(int(kUpperWrap), int(i) + p.hueSearch.y));
    [loop]
    while (i_lo + 1 < i_hi)
    {
        if (h > table.Load(i).hue) { i_lo = i; } else { i_hi = i; }
        i = (i_lo + i_hi) / 2;
    }
    return max(1u, i_hi);
}

float3 GamutCompressFwd<T : IAces2HueTable>(float3 JMh, float reachMaxM, Aces2Params p, T table)
{
    const float J = JMh.x;
    const float M = JMh.y;
    const float h = JMh.z;
    const float limit_J_max = p.shared.x;
    if (J <= 0.0) { return float3(0.0, 0.0, h); }
    if (M <= 0.0 || J > limit_J_max) { return float3(J, 0.0, h); }

    // 色相依存パラメータ(表を線形補間)。
    const uint i_hi = LookupHueInterval(h, p, table);
    const Aces2HueEntry lo = table.Load(i_hi - 1);
    const Aces2HueEntry hi = table.Load(i_hi);
    const float t = (h - lo.hue) / (hi.hue - lo.hue);
    const float2 JMcusp = float2(lerp(lo.cuspJ, hi.cuspJ, t), lerp(lo.cuspM, hi.cuspM, t));
    const float gamma_top_inv = lerp(lo.gammaTopInv, hi.gammaTopInv, t);
    const float gamma_bottom_inv = p.gamut.z;
    const float focusJ = lerp(JMcusp.x, p.gamut.x, min(1.0, kCuspMidBlend - (JMcusp.x / limit_J_max)));
    const float analyticalThreshold = lerp(JMcusp.x, limit_J_max, kFocusGainBlend);

    const float slope_gain = GetFocusGain(J, analyticalThreshold, limit_J_max, p.gamut.y);
    const float J_intersect_source = SolveJIntersect(J, M, focusJ, limit_J_max, slope_gain);
    const float gamut_slope = CompressionVectorSlope(J_intersect_source, focusJ, limit_J_max, slope_gain);
    const float J_intersect_cusp = SolveJIntersect(JMcusp.x, JMcusp.y, focusJ, limit_J_max, slope_gain);
    const float gamut_boundary_M = FindGamutBoundaryIntersection(JMcusp, limit_J_max, gamma_top_inv, gamma_bottom_inv,
        J_intersect_source, gamut_slope, J_intersect_cusp);
    if (gamut_boundary_M <= 0.0) { return float3(J, 0.0, h); }

    const float reachBoundaryM = EstimateLineBoundaryIntersectionM(J_intersect_source, gamut_slope, p.shared.y,
        limit_J_max, reachMaxM, limit_J_max);
    const float remappedM = RemapMFwd(M, gamut_boundary_M, reachBoundaryM);
    return float3(J_intersect_source + remappedM * gamut_slope, remappedM, h);
}

/**
* ACES 2.0 出力変換: シーンリニア(Rec.709)→ 表示リニア(Rec.709、1.0 = ピーク)。
* sRGB OETF は含まない。露出は事前適用のこと。表示ガマット外の残差(僅か)は呼び出し側で saturate。
*/
public float3 TonemapAces2<T : IAces2HueTable>(float3 linearRec709, Aces2Params p, T table)
{
    const float3 Aab = RgbToAab(linearRec709, p);
    const float3 JMh = AabToJMh(Aab, p);

    // 到達ガマット境界 M(均等 1° グリッドを線形補間)。
    const uint base = uint(JMh.z);
    const float tReach = JMh.z - float(base);
    const float reachMaxM = lerp(table.Load(base + kFirstNominal).reachM, table.Load(base + kFirstNominal + 1).reachM, tReach);

    const float h_rad = radians(JMh.z);
    const float cos_hr = cos(h_rad);
    const float sin_hr = sin(h_rad);
    const float Mnorm = ChromaCompressNorm(cos_hr, sin_hr, p.chroma.w);

    const float J_ts = ToneScaleAToJ(Aab.x, p);
    const float M_cp = ChromaCompressFwd(JMh.x, JMh.y, J_ts, Mnorm, reachMaxM, p);
    const float3 compressed = GamutCompressFwd(float3(J_ts, M_cp, JMh.z), reachMaxM, p, table);

    const float3 AabOut = float3(JToAchromatic(compressed.x, p.cam.z), compressed.y * cos_hr, compressed.y * sin_hr);
    return AabToRgbOut(AabOut, p);
}
