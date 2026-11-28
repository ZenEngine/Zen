// インスタンスごとの可視ビット(主ビュー)。カリング結果の可視リスト(相 1 + 相 2 = 視錐台・LOD・遮蔽を通って実際に描かれるクラスタ)を
// 走査し、クラスタが 1 つでもあるインスタンスのビットを立てる。結果は MeshletInstanceVisibilityPass(C++)が数フレーム遅れで読み戻し、
// テクスチャストリーミングの見積もりが「視錐台の内側だが遮蔽されているインスタンス」の要求を粗くするのに使う
// (Docs/Design/VideoMemoryBudget.md §8.5)。

import ZnShaders.Scene.MeshletGpuScene;

struct MeshletInstanceVisibilityConstants
{
    uint visibleListSrv;         // uint2 {instanceIndex, meshletIndex}
    uint countersSrv;            // カリングの counters([byte8] = 相 1 の件数、[byte12] = 相 2 で追記した件数)
    uint bitsUav;                // uint × wordCount(bit = インスタンスのスロット番号)
    uint wordCount;

    uint visibleMeshletCapacity; // 可視リストの容量(件数の頭打ち)
    uint _pad0;
    uint _pad1;
    uint _pad2;
};
ConstantBuffer<MeshletInstanceVisibilityConstants> gMeshletInstanceVisibility : register(b2);

[numthreads(64, 1, 1)]
[shader("compute")]
void CsMeshletInstanceVisibilityClear(uint3 dtid : SV_DispatchThreadID)
{
    if (dtid.x < gMeshletInstanceVisibility.wordCount)
    {
        RWByteAddressBuffer bits = (DescriptorHandle<RWByteAddressBuffer>)gMeshletInstanceVisibility.bitsUav;
        bits.Store(dtid.x * 4, 0u);
    }
}

[numthreads(64, 1, 1)]
[shader("compute")]
void CsMeshletInstanceVisibilityMark(uint3 groupId : SV_GroupID, uint3 gtid : SV_GroupThreadID)
{
    const uint slot = FlatTiledGroupIndex(groupId) * 64 + gtid.x;
    ByteAddressBuffer counters = (DescriptorHandle<ByteAddressBuffer>)gMeshletInstanceVisibility.countersSrv;
    // 可視リストは密: 相 1 が [0, n1)、相 2 が [n1, n1 + n2) へ追記する(一相のときは n2 = 0)。
    const uint total = min(counters.Load(8) + counters.Load(12), gMeshletInstanceVisibility.visibleMeshletCapacity);
    if (slot >= total)
    {
        return;
    }
    const uint2 visible = LoadVisibleListEntry(gMeshletInstanceVisibility.visibleListSrv, slot);
    if (visible.y == kEmptyMeshlet)
    {
        return;
    }
    const uint word = visible.x >> 5;
    if (word >= gMeshletInstanceVisibility.wordCount)
    {
        return;
    }
    RWByteAddressBuffer bits = (DescriptorHandle<RWByteAddressBuffer>)gMeshletInstanceVisibility.bitsUav;
    bits.InterlockedOr(word * 4, 1u << (visible.x & 31u));
}
