// 植生インスタンスのフラグ上位ビット(Foliage.md M7/M8)。MeshletInstanceGpu.flags の bit 8 以降は
// CPU インスタンスでは常に 0(= 既定挙動)で、GPU 生成の範囲だけが使う:
//   bit 8..15  = 距離フェード(0 = 不透明 / 1..255 = ディザ閾値。IGN >= fade/255 の画素を捨てる)
//   bit 16..23 = 風の強さスケール(0 = 1.0 / n = n/64。M8 プロファイル)
//   bit 24..31 = 風の速さスケール(同上)
// ディザは**ラスタ段**で行う(HW = PS discard / SW = 画素スキップ)= 深度もペイロードも書かれないので、
// 後段(リゾルブ/影/velocity)に穴は残らない。影(depth-only MS)はディザしない = フェード帯で影だけ先に消える。
module "ZnShaders.Scene.FoliageFade";

import ZnShaders.Core.Sampling;

// フェード 9bit: 下位 8bit = 閾値(0 = 不透明)、bit8 = 反転(インスタンスフラグ bit7 = kMeshletInstanceFlagInvertFade。
// メッシュ↔インポスタの補完ディザ: 同じ閾値で片方は IGN < t、もう片方は IGN >= t を残す)。
public uint FoliageFadeByte(uint flags)
{
    return ((flags >> 8) & 0xFFu) | (((flags & 0x80u) != 0) ? 0x100u : 0u);
}

/** true = この画素を捨てる(フェード中)。fadeBits の下位 8bit が 0 = 不透明(捨てない)。 */
public bool FoliageFadeDiscard(uint fadeBits, float2 pixel)
{
    const uint threshold = fadeBits & 0xFFu;
    if (threshold == 0)
    {
        return false;
    }
    const bool above = InterleavedGradientNoise(pixel) >= float(threshold) / 255.0;
    return ((fadeBits & 0x100u) != 0) ? !above : above;
}

/** 風の強さ/速さスケール(0 = 1.0)。 */
public float FoliageWindStrengthScale(uint flags)
{
    const uint bits = (flags >> 16) & 0xFFu;
    return bits == 0 ? 1.0 : float(bits) / 64.0;
}
public float FoliageWindSpeedScale(uint flags)
{
    const uint bits = (flags >> 24) & 0xFFu;
    return bits == 0 ? 1.0 : float(bits) / 64.0;
}

/** CPU 側(FoliageFeature)と対称: スケール s → 8bit(0 は「1.0」の意味なので、1.0 は 64 に写す)。 */
public uint FoliageEncodeWindScale(float scale)
{
    return clamp(uint(round(scale * 64.0)), 1u, 255u);
}
