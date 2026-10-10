// メッシュレット影の Masked のビン分け(Docs/Design/MeshletShadowMasked.md §3.4)。
// 影ビューのカリング結果(可視リスト)から、Masked のクラスタをマテリアルのバケットごとの区画へ数え上げソートで並べ、
// ビンごとの DispatchMesh 引数を作る。各ビンは**自分のクラスタだけ**を起動する(ビン数 × 可視クラスタ全数を起動しない)。
//
// ビンの index = バケット × kShadowBinRasterKinds + ラスタの種類(0 = HW メッシュシェーダ / 1 = SW ラスタ。SW は今は使わず
// 常に 0 個 = 後で Masked の SW ラスタを足すときの枠)。
// 段: Prepare(カウンタ 0・分類の起動引数)→ Classify(ビンごとに数える)→ Reserve(区画と DispatchMesh 引数)→ Scatter(並べる)。
// ビンの中の順序はアトミックで不定だが、影は深度だけ(Less)なので描く順で結果は変わらない。

import ZnShaders.Scene.MeshletGpuScene;

static const uint kShadowBinRasterKinds = 2;
static const uint kShadowBinArgsStrideBytes = 16; // DispatchMesh 引数(12B)を 16B 間隔で並べる

struct MeshletShadowBinConstants
{
    uint visibleListSrv;        // uint2 {instanceIndex, meshletIndex}(カリングの可視リスト)
    uint instancesSrv;
    uint meshesSrv;
    uint slotsSrv;              // スロットテーブル(バケット語)

    uint rangeArgsSrv;          // 起動範囲の DispatchMesh 引数(raw uint3。グループ数 = 可視リストの先頭からの要素数)
    uint countersSrv;           // 相 2: byte8 = 相 1 の生存数(可視リストの追記領域の先頭)
    uint slotBaseFromCounters;  // 1 = 範囲の先頭を counters[byte8] にする(相 2 の追記領域)
    uint visibleMeshletCapacity;

    uint binCount;              // ビン数 = バケット数 × kShadowBinRasterKinds
    uint binCountersUav;        // uint × binCount(Classify が数える → Reserve 後は Scatter の書き込みカーソル)
    uint binRangesUav;          // uint2 {offset, count} × binCount
    uint binArgsUav;            // uint3(DispatchMesh)× binCount、16B 間隔

    uint binnedListUav;         // uint × capacity(可視リストの slot index。ビンの区画ごとに連続)
    uint classifyArgsUav;       // uint3(Dispatch)。Classify / Scatter の起動引数
    // 不透明のビン(Docs/Design/ShadowOpaqueBins.md): 片面 = opaqueBinBase、両面 = opaqueBinBase + 1。
    // opaqueBinBase = バケット表の全長 × 2(Masked のビンの後ろ)。0xFFFFFFFF = 不透明はビンに入れない(従来の全体起動)。
    uint opaqueBinBase;
    uint opaqueHwOnly;          // 1 = カリングが [HW][SW] に詰めている: SW 区画(slot >= counters[byte16])の不透明はビンに入れない
};
ConstantBuffer<MeshletShadowBinConstants> gMeshletShadowBin : register(b2);

uint RangeElementCount()
{
    ByteAddressBuffer args = (DescriptorHandle<ByteAddressBuffer>)gMeshletShadowBin.rangeArgsSrv;
    const uint3 groups = args.Load3(0);
    return groups.x * groups.y * groups.z;
}

uint RangeSlotBase()
{
    if (gMeshletShadowBin.slotBaseFromCounters == 0)
    {
        return 0;
    }
    ByteAddressBuffer counters = (DescriptorHandle<ByteAddressBuffer>)gMeshletShadowBin.countersSrv;
    return counters.Load(8);
}

/** 可視リストの要素 flat のビン(Masked のバケットのビン / 不透明の片面・両面のビン。空き・範囲外・SW 担当は 0xFFFFFFFF)と slot。 */
uint2 ClassifyElement(uint flat)
{
    const uint invalid = 0xFFFFFFFFu;
    if (flat >= RangeElementCount())
    {
        return uint2(invalid, 0);
    }
    const uint slot = RangeSlotBase() + flat;
    if (slot >= gMeshletShadowBin.visibleMeshletCapacity)
    {
        return uint2(invalid, 0);
    }
    const uint2 visible = LoadVisibleListEntry(gMeshletShadowBin.visibleListSrv, slot);
    if (visible.y == kEmptyMeshlet)
    {
        return uint2(invalid, 0);
    }
    const MeshletInstanceRecord instance =
        LoadMeshletInstance(gMeshletShadowBin.instancesSrv, gMeshletShadowBin.meshesSrv, visible.x);
    const uint4 header = LoadMeshletHeader(instance.MeshletData(), visible.y);
    const uint bucketWord = LoadMeshletSlotRecord(gMeshletShadowBin.slotsSrv, instance.slotTableOffset, MeshletMaterialSlot(header)).y;
    if (MeshletSlotBucketHasFlag(bucketWord, kMeshletSlotBucketMasked))
    {
        const uint bin = MeshletSlotBucket(bucketWord) * kShadowBinRasterKinds + 0u; // 今は HW だけ
        return uint2(bin < gMeshletShadowBin.binCount ? bin : invalid, slot);
    }
    // 不透明(空きバケット = 片面の不透明として描く = 共有 MS の従来の判定と同じ)。
    if (gMeshletShadowBin.opaqueBinBase == invalid)
    {
        return uint2(invalid, 0);
    }
    if (gMeshletShadowBin.opaqueHwOnly != 0)
    {
        ByteAddressBuffer counters = (DescriptorHandle<ByteAddressBuffer>)gMeshletShadowBin.countersSrv;
        if (slot >= counters.Load(16))
        {
            return uint2(invalid, 0); // SW 担当(SW ラスタが描く)
        }
    }
    const uint bin = gMeshletShadowBin.opaqueBinBase + (MeshletSlotBucketHasFlag(bucketWord, kMeshletSlotBucketTwoSided) ? 1u : 0u);
    return uint2(bin < gMeshletShadowBin.binCount ? bin : invalid, slot);
}

/** 不透明のビン b(片面 0 / 両面 1)の要素か(wave でまとめる述語)。 */
bool IsOpaqueBin(uint2 binSlot, uint b)
{
    return gMeshletShadowBin.opaqueBinBase != 0xFFFFFFFFu && binSlot.x == gMeshletShadowBin.opaqueBinBase + b;
}

/**
* wave でまとめた原子加算(Docs/Design/ShadowOpaqueBins.md §2-2)。pred が真のレーンだけを数え、そのうち最小のレーンが
* 1 回だけ加算し、返った値を全レーンへ配る。戻り値 = このレーンの位置(pred が真のときだけ意味がある)。
* 全レーンが通ること(wave の操作の前に抜けない)。
*/
uint WaveReserve(RWByteAddressBuffer counters, bool pred, uint bin)
{
    const uint count = WaveActiveCountBits(pred);
    if (count == 0)
    {
        return 0; // 一様(count は wave で一様)
    }
    const uint prefix = WavePrefixCountBits(pred);
    const uint leader = WaveActiveMin(pred ? WaveGetLaneIndex() : 0xFFFFFFFFu); // 一様
    uint base = 0;
    if (WaveGetLaneIndex() == leader)
    {
        counters.InterlockedAdd(bin * 4, count, base);
    }
    return WaveReadLaneAt(base, leader) + prefix;
}

// カウンタを 0 にし、分類 / 振り分けの起動引数(1 スレッド = 1 要素・64 スレッド / グループ)を書く。
[numthreads(64, 1, 1)]
[shader("compute")]
void CsShadowBinPrepare(uint3 dtid : SV_DispatchThreadID)
{
    RWByteAddressBuffer counters = (DescriptorHandle<RWByteAddressBuffer>)gMeshletShadowBin.binCountersUav;
    if (dtid.x < gMeshletShadowBin.binCount)
    {
        counters.Store(dtid.x * 4, 0);
    }
    if (dtid.x == 0)
    {
        RWByteAddressBuffer classifyArgs = (DescriptorHandle<RWByteAddressBuffer>)gMeshletShadowBin.classifyArgsUav;
        classifyArgs.Store3(0, TiledDispatchMeshArgs((RangeElementCount() + 63) / 64));
    }
}

[numthreads(64, 1, 1)]
[shader("compute")]
void CsShadowBinClassify(uint3 groupId : SV_GroupID, uint3 gtid : SV_GroupThreadID)
{
    const uint2 binSlot = ClassifyElement(FlatTiledGroupIndex(groupId) * 64 + gtid.x);
    RWByteAddressBuffer counters = (DescriptorHandle<RWByteAddressBuffer>)gMeshletShadowBin.binCountersUav;
    // 不透明の 2 ビンは wave でまとめる(可視クラスタの大半 = 同じカウンタへの原子加算が数万回)。全レーンが通る。
    const bool opaque0 = IsOpaqueBin(binSlot, 0u);
    const bool opaque1 = IsOpaqueBin(binSlot, 1u);
    WaveReserve(counters, opaque0, gMeshletShadowBin.opaqueBinBase);
    WaveReserve(counters, opaque1, gMeshletShadowBin.opaqueBinBase + 1u);
    if (binSlot.x == 0xFFFFFFFFu || opaque0 || opaque1)
    {
        return;
    }
    counters.InterlockedAdd(binSlot.x * 4, 1); // Masked のビン(数が少ない)
}

// 区画(offset, count)と DispatchMesh 引数を書き、カウンタを書き込みカーソル(= offset)にする。ビン数は数十〜数百なので 1 スレッド。
[numthreads(1, 1, 1)]
[shader("compute")]
void CsShadowBinReserve()
{
    RWByteAddressBuffer counters = (DescriptorHandle<RWByteAddressBuffer>)gMeshletShadowBin.binCountersUav;
    RWByteAddressBuffer ranges = (DescriptorHandle<RWByteAddressBuffer>)gMeshletShadowBin.binRangesUav;
    RWByteAddressBuffer args = (DescriptorHandle<RWByteAddressBuffer>)gMeshletShadowBin.binArgsUav;
    uint offset = 0;
    for (uint bin = 0; bin < gMeshletShadowBin.binCount; ++bin)
    {
        const uint count = counters.Load(bin * 4);
        ranges.Store2(bin * 8, uint2(offset, count));
        // 0 個は 0 グループ = wave を立てない(count 0 の TiledDispatchMeshArgs は (0, 0, 1))。
        args.Store3(bin * kShadowBinArgsStrideBytes, TiledDispatchMeshArgs(count));
        counters.Store(bin * 4, offset);
        offset += count;
    }
}

[numthreads(64, 1, 1)]
[shader("compute")]
void CsShadowBinScatter(uint3 groupId : SV_GroupID, uint3 gtid : SV_GroupThreadID)
{
    const uint2 binSlot = ClassifyElement(FlatTiledGroupIndex(groupId) * 64 + gtid.x);
    RWByteAddressBuffer counters = (DescriptorHandle<RWByteAddressBuffer>)gMeshletShadowBin.binCountersUav;
    // 不透明の 2 ビンは wave でまとめて区画を取る(全レーンが通る)。カウンタは Reserve 後 = 書き込みカーソル。
    const bool opaque0 = IsOpaqueBin(binSlot, 0u);
    const bool opaque1 = IsOpaqueBin(binSlot, 1u);
    const uint position0 = WaveReserve(counters, opaque0, gMeshletShadowBin.opaqueBinBase);
    const uint position1 = WaveReserve(counters, opaque1, gMeshletShadowBin.opaqueBinBase + 1u);
    if (binSlot.x == 0xFFFFFFFFu)
    {
        return;
    }
    uint position = 0;
    if (opaque0)
    {
        position = position0;
    }
    else if (opaque1)
    {
        position = position1;
    }
    else
    {
        counters.InterlockedAdd(binSlot.x * 4, 1, position); // Masked のビン
    }
    RWByteAddressBuffer binned = (DescriptorHandle<RWByteAddressBuffer>)gMeshletShadowBin.binnedListUav;
    binned.Store(position * 4, binSlot.y);
}
