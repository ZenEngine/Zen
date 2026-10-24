// 髪(ストランド)の BSDF(Docs/Design/StrandHair.md §5.2)。単一散乱の 3 ローブ:
//   R   = 表面の反射(白いハイライト)
//   TT  = 透過(逆光の輝き。髪色が 1 回ぶん乗る)
//   TRT = 内部反射(色の付いた 2 本目のハイライト。髪色が 2 回ぶん乗る)
//
// 出典(論文・公開のコース資料。ソースコードは参照しない):
//   Marschner et al. 2003 "Light Scattering from Human Hair Fibers"(3 ローブ・縦方向 M と方位角 N の分離)
//   Karis 2016 "Physically Based Hair Shading in Unreal"(SIGGRAPH コース。実時間向けの各ローブの閉じた近似)
//
// 規約:
//   T = ストランドの接線(根 → 先。単位)、L = 光の向き(面 → 光。単位)、V = 視線(面 → 視点。単位)。
//   戻り値 S は「入射の余弦と 1/cos²θd を畳み込んだ」値: 出射放射輝度 = S × 光の放射照度(光に垂直な面で受けた値)。
//   = 立体角で積分すると反射率(白い髪で約 1、暗い髪は R だけが残る)。RendererTests の白炉テストがこれを固定する。
//
// この版に無いもの: 多重散乱(Dual Scattering の大域項・局所項)、色 → 吸収係数の対応(Chiang 2016。今は色をそのまま
// 「1 回通ったときの透過色」として使う)、環境光。
module "ZnShaders.Shading.Hair";

import ZnShaders.Core.Math;

public struct HairBsdfParams
{
    public float3 baseColor;      // 髪色(TT で 1 回・TRT で 2 回ぶんの吸収として乗る)
    public float roughness;       // 縦方向の粗さ(0..1。ローブの幅)
    public float cuticleShift;    // キューティクルの傾きによるローブのずれ(sin の空間。既定 0.035 ≒ 2°)
    public float specularScale;   // R ローブの倍率(既定 1。濡れ髪・整髪料)
};

public static const float kHairDefaultCuticleShift = 0.035;
static const float kHairIor = 1.55;
static const float kHairF0 = 0.04652; // ((1.55 − 1) / (1.55 + 1))²
static const float kHairMinRoughness = 0.08; // ローブの幅の下限(デルタ化と頂点補間の飛びを避ける)

public HairBsdfParams MakeHairBsdfParams(float3 baseColor, float roughness)
{
    HairBsdfParams p;
    p.baseColor = baseColor;
    p.roughness = roughness;
    p.cuticleShift = kHairDefaultCuticleShift;
    p.specularScale = 1.0;
    return p;
}

// 縦方向のローブ: sinθL + sinθV − ずれ を変数とする正規分布(sinθL について積分すると 1)。
float HairLongitudinal(float sinSum, float shift, float width)
{
    const float x = sinSum - shift;
    return exp(-0.5 * x * x / (width * width)) / (sqrt(TWO_PI) * width);
}

float HairFresnel(float cosTheta)
{
    const float m = 1.0 - saturate(cosTheta);
    const float m2 = m * m;
    return kHairF0 + (1.0 - kHairF0) * m2 * m2 * m;
}

// ローブごとの値(R, TT, TRT)。デバッグ表示・テスト用に分けて返す。
public struct HairLobes
{
    public float3 r;
    public float3 tt;
    public float3 trt;
};

public HairLobes EvaluateHairLobes(HairBsdfParams params, float3 T, float3 L, float3 V)
{
    const float sinThetaL = clamp(dot(T, L), -1.0, 1.0);
    const float sinThetaV = clamp(dot(T, V), -1.0, 1.0);
    // θd = (θV − θL) / 2 の余弦。
    const float cosThetaD = cos(0.5 * abs(asin(sinThetaV) - asin(sinThetaL)));

    // 方位角差 φ: 接線に垂直な面へ射影した L と V のなす角。
    const float3 Lp = L - sinThetaL * T;
    const float3 Vp = V - sinThetaV * T;
    const float cosPhi = clamp(dot(Lp, Vp) * rsqrt(max(dot(Lp, Lp) * dot(Vp, Vp), 1e-8)), -1.0, 1.0);
    const float cosHalfPhi = sqrt(saturate(0.5 + 0.5 * cosPhi));

    const float clampedRoughness = clamp(params.roughness, kHairMinRoughness, 1.0);
    const float width = clampedRoughness * clampedRoughness;
    const float sinSum = sinThetaL + sinThetaV;
    const float shift = params.cuticleShift;

    HairLobes lobes;

    // ---- R: ずれ −2α・幅 β。方位角は ¼ cos(φ/2)(∫dφ = 1)。フレネルは L と V の半角で。----
    {
        const float m = HairLongitudinal(sinSum, -2.0 * shift, width);
        const float n = 0.25 * cosHalfPhi;
        const float f = HairFresnel(sqrt(saturate(0.5 + 0.5 * dot(V, L))));
        lobes.r = float3(1.0, 1.0, 1.0) * (m * n * f * params.specularScale);
    }

    // ---- TT: ずれ +α・幅 β/2。前方(φ = π)に集中する。吸収は繊維の中を 1 回通るぶん。----
    {
        const float m = HairLongitudinal(sinSum, shift, width * 0.5);
        // 繊維の断面で見た屈折率(縦方向の傾きで見かけの屈折率が変わる)の近似。
        const float etaPrime = 1.19 / cosThetaD + 0.36 * cosThetaD;
        const float a = 1.0 / etaPrime;
        const float h = cosHalfPhi * (1.0 + a * (0.6 - 0.8 * cosPhi));
        const float f = HairFresnel(cosThetaD * sqrt(saturate(1.0 - h * h)));
        const float3 absorption = pow(max(params.baseColor, 1e-4), 0.5 * sqrt(saturate(1.0 - h * h * a * a)) / max(cosThetaD, 1e-3));
        const float n = exp(-3.65 * cosPhi - 3.98);
        lobes.tt = absorption * (m * n * (1.0 - f) * (1.0 - f));
    }

    // ---- TRT: ずれ +4α・幅 2β。後方(φ = 0)寄り。吸収は 2 回通るぶん。----
    {
        const float m = HairLongitudinal(sinSum, 4.0 * shift, width * 2.0);
        const float f = HairFresnel(cosThetaD * 0.5);
        const float3 absorption = pow(max(params.baseColor, 1e-4), 0.8 / max(cosThetaD, 1e-3));
        const float n = exp(17.0 * cosPhi - 16.78);
        lobes.trt = absorption * (m * n * (1.0 - f) * (1.0 - f) * f);
    }
    return lobes;
}

// 3 ローブの和。出射放射輝度 = 戻り値 × 光の放射照度。
public float3 EvaluateHairBsdf(HairBsdfParams params, float3 T, float3 L, float3 V)
{
    const HairLobes lobes = EvaluateHairLobes(params, T, L, V);
    return lobes.r + lobes.tt + lobes.trt;
}
