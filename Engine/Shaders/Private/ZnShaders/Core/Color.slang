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
