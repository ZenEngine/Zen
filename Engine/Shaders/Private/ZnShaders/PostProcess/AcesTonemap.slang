// ACES 2.0 トーンマップ(トーンスケール中心の近似実装)。
//
// ACES 2.0 出力変換の新トーンカーブ(Daniele Evo カーブ)を ACEScg(AP1)作業空間で
// per-channel 適用する。フル参照実装(Hellwig CAM の JMh 空間 + クロマ/ガマット圧縮)は
// 採らず、見た目の肝であるハイライトのロールオフ(path-to-white)と
// 「mid-gray 0.18 → 10 nits/100 nits」のトーン配置を再現する。
//
// **純関数**(入力色→表示リニア色。露出等の動的パラメータは呼び出し側が事前適用)なので、
// 将来のベイク CS がこのまま 3D LUT へ焼ける(shaper 経由)。LUT 化後もこのモジュールが
// 変換の単一の真実であり続ける。
module "ZnShaders.PostProcess.AcesTonemap";

// Rec.709(D65) ⇔ ACEScg(AP1, D60)。Bradford CAT 込みの標準行列。
static const float3x3 kRec709ToAp1 = float3x3(
    0.6130974, 0.3395231, 0.0473795,
    0.0701937, 0.9163539, 0.0134524,
    0.0206156, 0.1095698, 0.8698146);

static const float3x3 kAp1ToRec709 = float3x3(
    1.7048587, -0.6217160, -0.0831427,
    -0.1300768, 1.1407358, -0.0106590,
    -0.0239641, -0.1289755, 1.1529396);

// ---- ACES 2.0 トーンスケール(Daniele Evo)。SDR(ピーク 100 nits)向けの定数を事前計算済み。 ----
// 導出(n=100, n_r=100, g=1.15, c=0.18, c_d=10.013, w_g=0.14, t_1=0.04, r_hit=128):
//   m_1 = 0.5(m_0 + sqrt(m_0(m_0+4 t_1)))、m_2/s_2 は mid-gray と r_hit の制約から解く。
//   検証: x=0.18 → 0.100(=10.013 nits)、x=128 → 1.000(表示ピーク到達)。
static const float kAcesG = 1.15;       // コントラスト(dim surround)
static const float kAcesM2 = 1.0471030; // スケール
static const float kAcesS2 = 0.9198246; // シフト(≒ w_2 * m_1)
static const float kAcesT1 = 0.04;      // トゥ(フレア補償)

float AcesToneScale(float x)
{
    const float f = kAcesM2 * pow(max(x, 0.0) / (x + kAcesS2), kAcesG);
    return max(f * f / (f + kAcesT1), 0.0); // トゥ。x=128 でちょうど 1.0、以遠は僅かに超えるので呼び出し側で saturate
}

/**
* ACES 2.0 トーンマップ: シーンリニア(Rec.709)→ 表示リニア(Rec.709、[0,1])。
* sRGB OETF は含まない(呼び出し側で LinearToSrgb)。露出は事前適用のこと。
*/
public float3 TonemapAces2(float3 linearRec709)
{
    // AP1 で per-channel 適用(ACES 1.x 系 fit と同じ流儀。ハイライトの自然な脱色を得る)。
    const float3 ap1 = mul(kRec709ToAp1, linearRec709);
    const float3 tone = float3(AcesToneScale(ap1.x), AcesToneScale(ap1.y), AcesToneScale(ap1.z));
    // 表示ガマット(Rec.709)へ戻す。AP1→709 で出る負値/超過は単純クリップ(ガマット圧縮はフル実装で)。
    return saturate(mul(kAp1ToRec709, tone));
}
