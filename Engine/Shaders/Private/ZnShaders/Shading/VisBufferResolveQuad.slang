module "ZnShaders.Shading.VisBufferResolveQuad";

// VisBuffer コンピュートリゾルブの**分類(エンジン)とリゾルブ(cook 済みマテリアル)が共有する契約**。
// cbuffer を持たない(分類 CS は自分のパス定数を b2 に置く = リゾルブモジュールの cbuffer を引き込まない)。
// cook 済み DXIL が読む形式なので ZnShaders/ に置く(MaterialCooker の CacheStamp に入る)。

/** 1 グループのレーン数 = 16 quad。cook 側(MaterialBake)の numthreads と C++ の dispatch 引数の計算と一致させる。 */
public static const uint kVisBufferResolveGroupSize = 64;
public static const uint kVisBufferResolveQuadsPerGroup = kVisBufferResolveGroupSize / 4;

/**
* quad コマンド(32bit): bit 0..13 = quad x / bit 14..27 = quad y(= 画素 / 2)/ bit 28..31 = カバレッジ
* (bit i = quad 内の画素 i がこのバケット。0=左上 1=右上 2=左下 3=右下 = コンピュート微分の 1D quad 配置と同じ)。
*/
public uint2 VisBufferResolveQuadPosition(uint command)
{
    return uint2(command & 0x3FFFu, (command >> 14) & 0x3FFFu);
}
public uint VisBufferResolveQuadCoverage(uint command)
{
    return command >> 28;
}
public uint VisBufferResolvePackQuadCommand(uint2 quad, uint coverage)
{
    return (quad.x & 0x3FFFu) | ((quad.y & 0x3FFFu) << 14) | (coverage << 28);
}
/** quad 内の画素 i(0..3)の画面上のずれ(= コンピュート微分の 1D quad 配置)。 */
public uint2 VisBufferResolveQuadPixelOffset(uint index)
{
    return uint2(index & 1u, index >> 1);
}

/**
* payload(0 始まり)→ スロットレコード {パラメータブロック offset, バケット語} の**最小ロード**(~5 ロード)。
* 分類 CS(画素 → バケット)とリゾルブ(パラメータブロック offset)が使う。
*/
public uint2 FetchResolveSlotRecordFrom(uint visibleListSrv, uint instancesSrv, uint slotsSrv, uint payload)
{
    const uint slot = payload >> 7;

    ByteAddressBuffer visibleList = (DescriptorHandle<ByteAddressBuffer>)visibleListSrv;
    const uint2 visible = visibleList.Load2(slot * 8); // {instanceIndex, meshletIndex}

    ByteAddressBuffer instances = (DescriptorHandle<ByteAddressBuffer>)instancesSrv;
    const uint instanceBase = visible.x * 128;
    const uint meshletBufferSrv = instances.Load(instanceBase + 100); // misc0.y
    const uint slotTableOffset = instances.Load(instanceBase + 124);  // misc1.w

    // meshletBufferSrv は画素ごとのインスタンスから読んだ値 = wave 内で一様でない(nonuniform 必須)。
    ByteAddressBuffer meshletData = nonuniform((DescriptorHandle<ByteAddressBuffer>)meshletBufferSrv);
    const uint counts = meshletData.Load(visible.y * 32 + 28); // header.w = vertexCount | triCount<<8 | slot<<16
    const uint materialSlot = counts >> 16;

    ByteAddressBuffer slots = (DescriptorHandle<ByteAddressBuffer>)slotsSrv;
    return slots.Load2((slotTableOffset + materialSlot) * 8); // {paramOffset, bucketWord}
}
