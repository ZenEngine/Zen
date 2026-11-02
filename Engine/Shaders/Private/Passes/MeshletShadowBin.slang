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
    uint binCountersUav;        // uint × (binCount + 2)(Classify が数える → Reserve 後は Scatter の書き込みカーソル。末尾 2 語 = 延べ所属・超過)
    uint binRangesUav;          // uint2 {offset, count} × binCount
    uint binArgsUav;            // uint3(DispatchMesh)× binCount、16B 間隔

    uint binnedListUav;         // uint × binnedCapacity(可視リストの slot index。ビンの区画ごとに連続)
    uint classifyArgsUav;       // uint3(Dispatch)。Classify / Scatter の起動引数
    // 不透明のビン(Docs/Design/ShadowOpaqueBins.md): 片面 = opaqueBinBase、両面 = opaqueBinBase + 1。
    // opaqueBinBase = バケット表の全長 × 2(Masked のビンの後ろ)。0xFFFFFFFF = 不透明はビンに入れない(従来の全体起動)。
    uint opaqueBinBase;
    uint opaqueHwOnly;          // 1 = カリングが [HW][SW] に詰めている: SW 区画(slot >= counters[byte16])の不透明はビンに入れない
    uint binnedCapacity;        // 所属リストの要素数(= 可視数 × kShadowBinMembershipBudget。多重所属 R7)。超えた所属は書かない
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

/**
* 可視リストの要素 flat が入るビンの集合(Docs/Design/MeshletMultiMaterialClusters.md R7 = 多重所属)。要素は自分の範囲(材質)が属する
* ビンにちょうど 1 回ずつ入る: 不透明の片面 / 両面は opaque0 / opaque1(両方もありうる)、Masked はバケットのビン(同じバケットの範囲が
* 2 つあっても 1 回 = MaskedBinOfRange の重複除去)。単一材質のクラスタは今と同じちょうど 1 ビン(maskedBin)。空き・範囲外は valid = false。
*/
struct ElementBins
{
    bool valid;
    uint slot;
    bool opaque0;
    bool opaque1;
    uint maskedBin;     // 単一材質の Masked のビン(0xFFFFFFFF = 無し)。多材質は MaskedBinOfRange で範囲ごとに引く
    bool multiMaterial;
    uint rangeCount;
    uint4 header;
    MeshletInstanceRecord instance;
};

ElementBins ClassifyElement(uint flat)
{
    const uint invalid = 0xFFFFFFFFu;
    ElementBins e;
    e.valid = false;
    e.slot = 0;
    e.opaque0 = false;
    e.opaque1 = false;
    e.maskedBin = invalid;
    e.multiMaterial = false;
    e.rangeCount = 0;
    e.header = uint4(0, 0, 0, 0);
    if (flat >= RangeElementCount())
    {
        return e;
    }
    const uint slot = RangeSlotBase() + flat;
    if (slot >= gMeshletShadowBin.visibleMeshletCapacity)
    {
        return e;
    }
    const uint2 visible = LoadVisibleListEntry(gMeshletShadowBin.visibleListSrv, slot);
    if (visible.y == kEmptyMeshlet)
    {
        return e;
    }
    e.instance = LoadMeshletInstance(gMeshletShadowBin.instancesSrv, gMeshletShadowBin.meshesSrv, visible.x);
    e.header = LoadMeshletHeader(e.instance.MeshletData(), visible.y);
    e.valid = true;
    e.slot = slot;
    e.multiMaterial = MeshletIsMultiMaterial(e.header);
    e.rangeCount = MeshletMaterialRangeCount(e.header);
    // 不透明のビンに入れてよいか(SW 担当 = SW ラスタが描く。opaqueHwOnly はクラスタ単位)。
    bool opaqueAllowed = gMeshletShadowBin.opaqueBinBase != invalid;
    if (opaqueAllowed && gMeshletShadowBin.opaqueHwOnly != 0)
    {
        ByteAddressBuffer counters = (DescriptorHandle<ByteAddressBuffer>)gMeshletShadowBin.countersSrv;
        opaqueAllowed = slot < counters.Load(16);
    }
    [loop]
    for (uint r = 0; r < e.rangeCount; ++r)
    {
        const MeshletMaterialRange range = LoadMeshletMaterialRange(e.instance.MeshletData(), e.instance.trianglesOffsetBytes, e.header, r);
        const uint bucketWord = LoadMeshletSlotRecord(gMeshletShadowBin.slotsSrv, e.instance.slotTableOffset, range.slot).y;
        if (MeshletSlotBucketHasFlag(bucketWord, kMeshletSlotBucketMasked))
        {
            const uint bin = MeshletSlotBucket(bucketWord) * kShadowBinRasterKinds + 0u; // 今は HW だけ
            e.maskedBin = (!e.multiMaterial && bin < gMeshletShadowBin.binCount) ? bin : e.maskedBin;
        }
        else if (opaqueAllowed)
        {
            // 不透明(空きバケット = 片面の不透明として描く = 共有 MS の従来の判定と同じ)。
            const bool twoSided = MeshletSlotBucketHasFlag(bucketWord, kMeshletSlotBucketTwoSided);
            const uint bin = gMeshletShadowBin.opaqueBinBase + (twoSided ? 1u : 0u);
            e.opaque0 = e.opaque0 || (!twoSided && bin < gMeshletShadowBin.binCount);
            e.opaque1 = e.opaque1 || (twoSided && bin < gMeshletShadowBin.binCount);
        }
    }
    return e;
}

/**
* 多材質の要素の範囲 r が Masked で、r より前の範囲に同じバケットが無いときだけ true とビン(重複除去 = 配列を持たない一様な二重ループ。
* 範囲は 4 以下が普通)。Classify と Scatter が同じ関数を通す = 数える集合と書く集合が一致する。
*/
bool MaskedBinOfRange(ElementBins e, uint r, out uint bin)
{
    bin = 0xFFFFFFFFu;
    const MeshletMaterialRange range = LoadMeshletMaterialRange(e.instance.MeshletData(), e.instance.trianglesOffsetBytes, e.header, r);
    const uint bucketWord = LoadMeshletSlotRecord(gMeshletShadowBin.slotsSrv, e.instance.slotTableOffset, range.slot).y;
    if (!MeshletSlotBucketHasFlag(bucketWord, kMeshletSlotBucketMasked))
    {
        return false;
    }
    const uint bucket = MeshletSlotBucket(bucketWord);
    bool seen = false;
    [loop]
    for (uint q = 0; q < r && !seen; ++q)
    {
        const MeshletMaterialRange other = LoadMeshletMaterialRange(e.instance.MeshletData(), e.instance.trianglesOffsetBytes, e.header, q);
        const uint otherWord = LoadMeshletSlotRecord(gMeshletShadowBin.slotsSrv, e.instance.slotTableOffset, other.slot).y;
        seen = MeshletSlotBucketHasFlag(otherWord, kMeshletSlotBucketMasked) && MeshletSlotBucket(otherWord) == bucket;
    }
    bin = bucket * kShadowBinRasterKinds + 0u;
    return !seen && bin < gMeshletShadowBin.binCount;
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
// カウンタの末尾 2 語 = {延べ所属数, 所属リストの容量を超えた数}(Reserve が毎回書く。R7)。
[numthreads(64, 1, 1)]
[shader("compute")]
void CsShadowBinPrepare(uint3 dtid : SV_DispatchThreadID)
{
    RWByteAddressBuffer counters = (DescriptorHandle<RWByteAddressBuffer>)gMeshletShadowBin.binCountersUav;
    if (dtid.x < gMeshletShadowBin.binCount + 2u)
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
    const ElementBins e = ClassifyElement(FlatTiledGroupIndex(groupId) * 64 + gtid.x);
    RWByteAddressBuffer counters = (DescriptorHandle<RWByteAddressBuffer>)gMeshletShadowBin.binCountersUav;
    // 不透明の 2 ビンは wave でまとめる(可視クラスタの大半 = 同じカウンタへの原子加算が数万回)。全レーンが通る。
    // 多材質の要素は両方に入りうる(多重所属)ので「どちらか 1 つ」で抜けない。
    WaveReserve(counters, e.opaque0, gMeshletShadowBin.opaqueBinBase);
    WaveReserve(counters, e.opaque1, gMeshletShadowBin.opaqueBinBase + 1u);
    if (!e.valid)
    {
        return;
    }
    if (!e.multiMaterial)
    {
        if (e.maskedBin != 0xFFFFFFFFu)
        {
            counters.InterlockedAdd(e.maskedBin * 4, 1); // Masked のビン(数が少ない)
        }
        return;
    }
    [loop]
    for (uint r = 0; r < e.rangeCount; ++r)
    {
        uint bin;
        if (MaskedBinOfRange(e, r, bin))
        {
            counters.InterlockedAdd(bin * 4, 1);
        }
    }
}

// 区画(offset, count)と DispatchMesh 引数を書き、カウンタを書き込みカーソル(= offset)にする。ビン数は数十〜数百なので 1 スレッド。
// 延べ所属数が所属リストの容量(binnedCapacity = 可視数 × kShadowBinMembershipBudget)を超えたら、区画の数を容量に丸める(offset は丸めない
// 累積 = ビン同士の区画が重ならない)。Scatter は容量の外を書かない。末尾 2 語は超過の有無に依らず毎回書く(前のフレームの値を残さない)。
[numthreads(1, 1, 1)]
[shader("compute")]
void CsShadowBinReserve()
{
    RWByteAddressBuffer counters = (DescriptorHandle<RWByteAddressBuffer>)gMeshletShadowBin.binCountersUav;
    RWByteAddressBuffer ranges = (DescriptorHandle<RWByteAddressBuffer>)gMeshletShadowBin.binRangesUav;
    RWByteAddressBuffer args = (DescriptorHandle<RWByteAddressBuffer>)gMeshletShadowBin.binArgsUav;
    const uint capacity = gMeshletShadowBin.binnedCapacity;
    uint offset = 0;
    for (uint bin = 0; bin < gMeshletShadowBin.binCount; ++bin)
    {
        const uint count = counters.Load(bin * 4);
        const uint stored = min(count, capacity - min(offset, capacity));
        ranges.Store2(bin * 8, uint2(offset, stored));
        // 0 個は 0 グループ = wave を立てない(count 0 の TiledDispatchMeshArgs は (0, 0, 1))。
        args.Store3(bin * kShadowBinArgsStrideBytes, TiledDispatchMeshArgs(stored));
        counters.Store(bin * 4, offset);
        offset += count;
    }
    counters.Store2(gMeshletShadowBin.binCount * 4, uint2(offset, offset > capacity ? offset - capacity : 0u));
}

[numthreads(64, 1, 1)]
[shader("compute")]
void CsShadowBinScatter(uint3 groupId : SV_GroupID, uint3 gtid : SV_GroupThreadID)
{
    const ElementBins e = ClassifyElement(FlatTiledGroupIndex(groupId) * 64 + gtid.x);
    RWByteAddressBuffer counters = (DescriptorHandle<RWByteAddressBuffer>)gMeshletShadowBin.binCountersUav;
    // 不透明の 2 ビンは wave でまとめて区画を取る(全レーンが通る)。カウンタは Reserve 後 = 書き込みカーソル。
    const uint position0 = WaveReserve(counters, e.opaque0, gMeshletShadowBin.opaqueBinBase);
    const uint position1 = WaveReserve(counters, e.opaque1, gMeshletShadowBin.opaqueBinBase + 1u);
    if (!e.valid)
    {
        return;
    }
    RWByteAddressBuffer binned = (DescriptorHandle<RWByteAddressBuffer>)gMeshletShadowBin.binnedListUav;
    const uint capacity = gMeshletShadowBin.binnedCapacity;
    if (e.opaque0 && position0 < capacity)
    {
        binned.Store(position0 * 4, e.slot);
    }
    if (e.opaque1 && position1 < capacity)
    {
        binned.Store(position1 * 4, e.slot);
    }
    if (!e.multiMaterial)
    {
        if (e.maskedBin != 0xFFFFFFFFu)
        {
            uint position;
            counters.InterlockedAdd(e.maskedBin * 4, 1, position); // Masked のビン
            if (position < capacity)
            {
                binned.Store(position * 4, e.slot);
            }
        }
        return;
    }
    [loop]
    for (uint r = 0; r < e.rangeCount; ++r)
    {
        uint bin;
        if (MaskedBinOfRange(e, r, bin))
        {
            uint position;
            counters.InterlockedAdd(bin * 4, 1, position);
            if (position < capacity)
            {
                binned.Store(position * 4, e.slot);
            }
        }
    }
}
