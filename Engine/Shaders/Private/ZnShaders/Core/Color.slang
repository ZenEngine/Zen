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
