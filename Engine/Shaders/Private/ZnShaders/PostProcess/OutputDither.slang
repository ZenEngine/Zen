// 出力のディザ(SDR の最終の量子化の直前。設計 = Docs/Design/HdrOutput.md §12)。
// C++ の対 = ZnRenderer/PostProcess/OutputDitherMath.h(同じ式。テストの基準)。
//
// 符号化後の空間(sRGB)で ±1 段の三角分布(TPDF)の雑音を足してから、描く先の UNORM(8 bit / 10 bit)へ丸めさせる。
//  - 模様 = 64×64 のブルーノイズ(void-and-cluster。gen_blue_noise.py が作る表。raw バッファに 1 画素 1 バイト)。
//    値 u を三角分布の逆累積で [-1, 1] へ写す(ブルーノイズの空間の性質はほぼ保たれる)。
//  - 1 段 = 1 / levels(8 bit = 255 / 10 bit = 1023)。RGB に同じ値を足す(色の雑音を出さない)。
//  - 0 と 1 の近く(1 段以内)は振れ幅を絞る = 真っ黒・真っ白はそのまま(画面フェードの黒・UI の白が濁らない)。
//  - 模様のずらし(offset)はフレーム番号から C++ が決める(時刻・乱数の種は使わない = 同じフレームは同じ画)。
module "ZnShaders.PostProcess.OutputDither";

public static const uint kOutputDitherNoiseSize = 64;

public struct OutputDitherParams
{
    public uint noiseIndex; // ブルーノイズ(64×64 バイト)の raw SRV。0xFFFFFFFF = ディザなし
    public float levels;    // 1 段の逆数(255 / 1023)。0 = ディザなし
    public uint offsetX;    // 模様のずらし(0..63。フレーム番号から決まる)
    public uint offsetY;
};

/** ブルーノイズの値(0..255 を (u + 0.5) / 256 = (0, 1) の一様分布へ)。 */
public float LoadOutputDitherNoise(uint noiseIndex, uint2 pixel, uint2 offset)
{
    const uint2 cell = (pixel + offset) & (kOutputDitherNoiseSize - 1);
    const uint index = cell.y * kOutputDitherNoiseSize + cell.x;
    DescriptorHandle<ByteAddressBuffer> handle = (DescriptorHandle<ByteAddressBuffer>)noiseIndex;
    ByteAddressBuffer noise = handle;
    const uint word = noise.Load(index & ~3u);
    const uint value = (word >> ((index & 3u) * 8u)) & 0xFFu;
    return (float(value) + 0.5) / 256.0;
}

/** (0, 1) の一様分布 → [-1, 1] の三角分布(逆累積)。 */
public float OutputDitherTriangular(float u)
{
    const float t = u * 2.0 - 1.0;
    return t < 0.0 ? sqrt(t + 1.0) - 1.0 : 1.0 - sqrt(1.0 - t);
}

/** 符号化後の色(0..1)へディザを足す。振れ幅は 0 / 1 から 1 段以内で絞る(端の値は変えない)。 */
public float3 ApplyOutputDither(float3 encoded, uint2 pixel, OutputDitherParams params)
{
    if (params.levels <= 0.0 || params.noiseIndex == 0xFFFFFFFFu)
    {
        return encoded;
    }
    const float n = OutputDitherTriangular(LoadOutputDitherNoise(params.noiseIndex, pixel, uint2(params.offsetX, params.offsetY)));
    const float3 c = saturate(encoded);
    const float3 amplitude = saturate(min(c, 1.0 - c) * params.levels); // 端から 1 段以内は比例して小さく
    return saturate(c + n * amplitude / params.levels);
}
