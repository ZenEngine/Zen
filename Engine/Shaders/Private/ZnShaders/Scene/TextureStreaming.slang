module "ZnShaders.Scene.TextureStreaming";

// テクスチャストリーミングの常駐下限 mip 表(Docs/Design/VideoMemoryBudget.md §8)。
// bindless の固定番号 0(C++ rhi::WellKnownSrv::TextureMinMip。RhiTypes.h)に置かれた raw バッファで、
// bindless SRV index ごとに 1 バイト:
//   bit 0..6 = 常駐している最も細かい mip(サンプルのクランプ値)
//   bit 7    = ストリーミング中の印(C++ TextureStreamer::kMinMipStreamedFlag)
// ストリーミング対象外のテクスチャは 0(= クランプなし)。未解決の参照(SRV 0xFFFFFF)は表の範囲外 = 読み出しは 0。

public static const uint kWellKnownSrvTextureMinMip = 0u;
public static const uint kTextureStreamedFlag = 0x80u;
// 同じバッファの後半(byte = kTextureTailMipTableOffset + SRV index)= mip tail の先頭(常に常駐する最も細かい mip。対象外は 0)。
// C++ TextureStreamer::kTailMipTableOffset(= rhi::BindlessResourceCapacity)と同じ値。影の Masked の切り抜きが
// ストリーミングに左右されないようにクランプする(ShadowCache.md §14.2 の (b))。
public static const uint kTextureTailMipTableOffset = 65536u;

/** 表の生の 1 バイト(bit 7 = ストリーミング中の印)。 */
public uint LoadTextureStreamingByte(uint srvIndex)
{
    DescriptorHandle<ByteAddressBuffer> tableHandle = (DescriptorHandle<ByteAddressBuffer>)kWellKnownSrvTextureMinMip;
    ByteAddressBuffer table = tableHandle;
    const uint word = table.Load(srvIndex & ~3u);
    return (word >> ((srvIndex & 3u) * 8u)) & 0xFFu;
}

/** mip tail の先頭(常に常駐する最も細かい mip。ストリーミング対象外は 0 = 全 mip が常駐)。 */
public float LoadTextureTailMip(uint srvIndex)
{
    return float(LoadTextureStreamingByte(kTextureTailMipTableOffset + srvIndex));
}

/** サンプルのクランプ値(常駐している最も細かい mip。対象外は 0)。 */
public float LoadTextureMinMip(uint srvIndex)
{
    return float(LoadTextureStreamingByte(srvIndex) & 0x7Fu);
}
