// 色空間変換ユーティリティ(表示用 OETF 等)。トーンマップ演算子(GT/ACES)はパス側に置き、
// ここには純粋な色空間変換だけを集める。
module "ZnShaders.Core.Color";

// リニア → sRGB OETF(表示用ガンマ。piecewise 正確版)。
public float3 LinearToSrgb(float3 c)
{
    const float3 lo = c * 12.92;
    const float3 hi = 1.055 * pow(max(c, 0.0), 1.0 / 2.4) - 0.055;
    return select(c <= 0.0031308, lo, hi);
}

// リニア RGB の測光輝度(Rec.709/sRGB 原色)。露出計測など物理量として扱う場合に使う。
public float Luminance(float3 c)
{
    return dot(c, float3(0.2126, 0.7152, 0.0722));
}

// 知覚 luma(Rec.601 係数)。FXAA / TAA のブレンド重みなど「見た目の明るさ」の代理指標に使う。
public float LumaRec601(float3 c)
{
    return dot(c, float3(0.299, 0.587, 0.114));
}

// sRGB → リニア(EOTF の逆。piecewise 正確版)。LinearToSrgb の逆関数。
public float3 SrgbToLinear(float3 c)
{
    const float3 lo = c / 12.92;
    const float3 hi = pow(max((c + 0.055) / 1.055, 0.0), 2.4);
    return select(c <= 0.04045, lo, hi);
}

// ---- 表示出力(HDR)の符号化。設計 = Docs/Design/HdrOutput.md ----
// 中間の単位は「表示リニア・1.0 = 100 nits・Rec.709 原色」(kDisplayReferenceNits)。

// 表示リニアの基準輝度: 1.0 = 100 nits(scRGB は 1.0 = 80 nits なので出力段で 100/80 倍する)。
public static const float kDisplayReferenceNits = 100.0;
public static const float kScRgbReferenceNits = 80.0;

// リニア Rec.709 → リニア Rec.2020(D65 同士。ITU-R BT.2087 の行列)。
public float3 Rec709ToRec2020(float3 c)
{
    return float3(
        dot(c, float3(0.627403896, 0.329283039, 0.0433130657)),
        dot(c, float3(0.0690972894, 0.919540395, 0.0113623156)),
        dot(c, float3(0.0163914389, 0.0880133079, 0.895595253)));
}

// リニア Rec.2020 → リニア Rec.709(上の逆行列)。Rec.709 の外の色は負になる(呼び出し側で扱う)。
public float3 Rec2020ToRec709(float3 c)
{
    return float3(
        dot(c, float3(1.66049100, -0.58764114, -0.07284986)),
        dot(c, float3(-0.12455047, 1.13289990, -0.00834942)),
        dot(c, float3(-0.01815076, -0.10057890, 1.11872966)));
}

// SMPTE ST 2084(PQ)の逆 EOTF: 絶対輝度(nits)→ 信号 [0,1]。負は 0、10000 nits 超は 1 に飽和。
public float3 NitsToPq(float3 nits)
{
    const float m1 = 0.1593017578125;  // 2610 / 16384
    const float m2 = 78.84375;         // 2523 / 4096 * 128
    const float c1 = 0.8359375;        // 3424 / 4096
    const float c2 = 18.8515625;       // 2413 / 4096 * 32
    const float c3 = 18.6875;          // 2392 / 4096 * 32
    const float3 y = saturate(nits / 10000.0);
    const float3 ym = pow(y, m1);
    return pow((c1 + c2 * ym) / (1.0 + c3 * ym), m2);
}

// PQ 信号 [0,1] → 絶対輝度(nits)。NitsToPq の逆(検証・デバッグ用)。
public float3 PqToNits(float3 pq)
{
    const float m1 = 0.1593017578125;
    const float m2 = 78.84375;
    const float c1 = 0.8359375;
    const float c2 = 18.8515625;
    const float c3 = 18.6875;
    const float3 np = pow(saturate(pq), 1.0 / m2);
    const float3 l = max(np - c1, 0.0) / (c2 - c3 * np);
    return pow(l, 1.0 / m1) * 10000.0;
}
