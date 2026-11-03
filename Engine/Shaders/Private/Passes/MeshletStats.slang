// メッシュレットの描画量の計数(デバッグ。stats.Meshlet が有効なときだけ積まれる)。
// カリング結果の可視リストを走査し、可視クラスタ数・三角形数(内訳: SW 担当・Masked)を数えて 8 uint の結果へ書く。
// 結果は MeshletStats(C++)が数フレーム遅れで読み戻してログへ出す(UE との描画量の比較用)。

import ZnShaders.Scene.MeshletGpuScene;

struct MeshletStatsConstants
{
    uint visibleListSrv;       // uint2 {instanceIndex, meshletIndex}
    uint instancesSrv;
    uint meshesSrv;
    uint slotsSrv;

    uint rangeArgsSrv;         // 走査範囲の DispatchMesh 引数(グループ数 = 要素数)
    uint countersSrv;          // カリングの counters
    uint slotBaseFromCounters; // 1 = 範囲の先頭を counters[byte8] にする(相 2 の追記領域)
    uint swSplit;              // 1 = 可視リストが [HW][SW] の 2 区画(先頭からの index >= counters[byte16] が SW 担当)

    uint hasMaskedBuckets;
    uint visibleMeshletCapacity;
    uint statsUav;             // uint × 23: [0] クラスタ [1] 三角形 [2] SW クラスタ [3] SW 三角形 [4] Masked クラスタ [5] Masked 三角形 [6] 可視インスタンス [7] 合計スロット
                               //           [8] [9] は C++ が木のカウンタを写す(ここでは書かない) [10] 根のクラスタ [11] 根の三角形
                               //           SW 担当の内訳(SW ラスタのレーンの埋まり方。Docs/Design/RenderPipeline.md §2-1-l):
                               //           [12] Σ32·ceil(三角形/32) [13..20] 三角形数の度数(16 刻み: 1〜16, 17〜32, …, 113〜128)
                               //           [21] Σ頂点 [22] Σ32·ceil(頂点/32)
                               //           多材質クラスタ(Docs/Design/MeshletMultiMaterialClusters.md §5): [23] クラスタ [24] 三角形 [25] Σ範囲数
                               //           [26] 範囲の描画の分類(Masked / 両面)が 2 種以上 = 複数のバケット(影は複数のビン)で起動されるクラスタ
                               //           [27] Σ頂点(全クラスタ。stats.MicroPoly の Verts)
    uint dumpUav;              // 可視リストの書き出し(stats.Meshlet.DumpVisible)。0xFFFFFFFF = 書かない。[0] 件数、byte 16 から uint2 {instance, meshlet}
    uint dumpCapacity;         // 書き出しの最大件数
    uint _pad0;
    uint _pad1;
    uint _pad2;
};
ConstantBuffer<MeshletStatsConstants> gMeshletStats : register(b2);

static const uint kMeshletStatsValues = 42; // C++ の MeshletStats::kValuesPerSlot と同じ([28..41] は C++ が木のカウンタを写す)

[numthreads(32, 1, 1)]
[shader("compute")]
void CsMeshletStatsClear(uint3 dtid : SV_DispatchThreadID)
{
    RWByteAddressBuffer stats = (DescriptorHandle<RWByteAddressBuffer>)gMeshletStats.statsUav;
    for (uint i = dtid.x; i < kMeshletStatsValues; i += 32)
    {
        stats.Store(i * 4, 0);
    }
    if (dtid.x == 0 && gMeshletStats.dumpUav != 0xFFFFFFFFu)
    {
        RWByteAddressBuffer dump = (DescriptorHandle<RWByteAddressBuffer>)gMeshletStats.dumpUav;
        dump.Store(0, 0);
    }
}

[numthreads(64, 1, 1)]
[shader("compute")]
void CsMeshletStatsCount(uint3 groupId : SV_GroupID, uint3 gtid : SV_GroupThreadID)
{
    const uint flat = FlatTiledGroupIndex(groupId) * 64 + gtid.x;
    ByteAddressBuffer args = (DescriptorHandle<ByteAddressBuffer>)gMeshletStats.rangeArgsSrv;
    const uint3 groups = args.Load3(0);
    if (flat >= groups.x * groups.y * groups.z)
    {
        return;
    }
    ByteAddressBuffer counters = (DescriptorHandle<ByteAddressBuffer>)gMeshletStats.countersSrv;
    if (flat == 0)
    {
        // [6] 可視インスタンス数(カリングの counters[byte0])/ [7] 可視インスタンスの合計スロット数(counters[byte4])
        RWByteAddressBuffer statsHeader = (DescriptorHandle<RWByteAddressBuffer>)gMeshletStats.statsUav;
        statsHeader.Store2(24, counters.Load2(0));
    }
    const uint slot = (gMeshletStats.slotBaseFromCounters != 0 ? counters.Load(8) : 0) + flat;
    if (slot >= gMeshletStats.visibleMeshletCapacity)
    {
        return;
    }
    const uint2 visible = LoadVisibleListEntry(gMeshletStats.visibleListSrv, slot);
    if (visible.y == kEmptyMeshlet)
    {
        return;
    }
    const MeshletInstanceRecord instance = LoadMeshletInstance(gMeshletStats.instancesSrv, gMeshletStats.meshesSrv, visible.x);
    const uint4 header = LoadMeshletHeader(instance.MeshletData(), visible.y);
    const uint triangles = MeshletTriangleCount(header);
    const bool sw = gMeshletStats.swSplit != 0 && slot >= counters.Load(16);
    // Masked のクラスタ数 = いずれかの範囲が Masked、三角形数 = Masked の範囲の三角形の和(多材質クラスタ。MeshletMultiMaterialClusters.md R10)。
    const bool masked = MeshletAnySlotIsMasked(gMeshletStats.slotsSrv, instance.MeshletData(), instance, header, gMeshletStats.hasMaskedBuckets);
    const bool multiMaterial = MeshletIsMultiMaterial(header);
    const uint rangeCount = MeshletMaterialRangeCount(header);
    uint maskedTriangles = 0;
    bool crossesBuckets = false;
    if (masked || multiMaterial)
    {
        const uint classMask = kMeshletSlotBucketMasked | kMeshletSlotBucketTwoSided;
        uint firstClass = 0;
        [loop]
        for (uint r = 0; r < rangeCount; ++r)
        {
            const MeshletMaterialRange range = LoadMeshletMaterialRange(instance.MeshletData(), instance.trianglesOffsetBytes, header, r);
            const uint bucketWord = LoadMeshletSlotRecord(gMeshletStats.slotsSrv, instance.slotTableOffset, range.slot).y;
            maskedTriangles += (masked && MeshletSlotBucketHasFlag(bucketWord, kMeshletSlotBucketMasked)) ? range.triangleCount : 0u;
            const uint bucketClass = bucketWord & classMask;
            firstClass = r == 0 ? bucketClass : firstClass;
            crossesBuckets = crossesBuckets || bucketClass != firstClass;
        }
    }

    RWByteAddressBuffer stats = (DescriptorHandle<RWByteAddressBuffer>)gMeshletStats.statsUav;
    stats.InterlockedAdd(0, 1);
    stats.InterlockedAdd(4, triangles);
    stats.InterlockedAdd(108, MeshletVertexCount(header)); // [27] 全クラスタの頂点
    if (sw)
    {
        stats.InterlockedAdd(8, 1);
        stats.InterlockedAdd(12, triangles);
        // SW ラスタのレーンの埋まり方(32 レーン単位で回したときに要るレーン数・三角形数の度数・頂点)。
        const uint vertices = MeshletVertexCount(header);
        stats.InterlockedAdd(48, (triangles + 31) / 32 * 32);
        stats.InterlockedAdd(52 + min((max(triangles, 1u) - 1) / 16, 7u) * 4, 1);
        stats.InterlockedAdd(84, vertices);
        stats.InterlockedAdd(88, (vertices + 31) / 32 * 32);
    }
    if (masked)
    {
        stats.InterlockedAdd(16, 1);
        stats.InterlockedAdd(20, maskedTriangles);
    }
    if (multiMaterial)
    {
        stats.InterlockedAdd(92, 1);
        stats.InterlockedAdd(96, triangles);
        stats.InterlockedAdd(100, rangeCount);
        stats.InterlockedAdd(104, crossesBuckets ? 1u : 0u);
    }
    // 根(親で代替できないクラスタ = parentError が無限大)。cullInfo が無いメッシュ(DAG なし)は全部を根と数える。
    bool root = true;
    if (instance.cullInfoOffsetBytes != 0)
    {
        const uint base = instance.cullInfoOffsetBytes + visible.y * kMeshletCullInfoStrideBytes;
        root = asfloat(instance.MeshletData().Load(base + 36)) > 1e30;
    }
    if (root)
    {
        stats.InterlockedAdd(40, 1);
        stats.InterlockedAdd(44, triangles);
    }
    if (gMeshletStats.dumpUav != 0xFFFFFFFFu)
    {
        RWByteAddressBuffer dump = (DescriptorHandle<RWByteAddressBuffer>)gMeshletStats.dumpUav;
        uint index;
        dump.InterlockedAdd(0, 1, index);
        if (index < gMeshletStats.dumpCapacity)
        {
            dump.Store2(16 + index * 8, visible);
        }
    }
}
