// テスト専用(RendererTests の HairLayerTest)。髪の層の挿入(Docs/Design/StrandHair.md §4.4)の土台の確認:
// グループ共有メモリ上の 64bit 値へ InterlockedMax で挿入ソートできるか(機能の有無と結果の決定性)。
// 1 グループ = 256 スレッド。各スレッドが 1 つの値(上位 = 順序の鍵)を、共有の K 層へ「大きい順」に挿入する:
//   層 0 から順に InterlockedMax(層, 値, 元の値) → 元の値と自分の値の小さい方を持って次の層へ(はじき出し)。
// 全スレッドが終わったら、層の中身は「全スレッドの値の上位 K 個を大きい順」になっているはず(挿入の順に依らない)。
// 参照されない限り PSO 化されない。
struct HairLayerTestConstants
{
    uint valuesSrv;   // ByteAddressBuffer: uint64 × 256(スレッドごとの値。0 = 何も挿入しない)
    uint resultUav;   // RWByteAddressBuffer: uint64 × kLayerCount(挿入後の層)
    uint _pad0;
    uint _pad1;
};
ConstantBuffer<HairLayerTestConstants> gHairLayerTest : register(b2);

static const uint kLayerCount = 8;
groupshared uint64_t gLayers[kLayerCount];

[numthreads(16, 16, 1)]
[shader("compute")]
void CsHairLayerInsert(uint3 groupThreadId : SV_GroupThreadID, uint groupIndex : SV_GroupIndex)
{
    if (groupIndex < kLayerCount)
    {
        gLayers[groupIndex] = 0;
    }
    GroupMemoryBarrierWithGroupSync();

    ByteAddressBuffer values = (DescriptorHandle<ByteAddressBuffer>)gHairLayerTest.valuesSrv;
    const uint2 words = values.Load2(groupIndex * 8);
    uint64_t carried = (uint64_t(words.y) << 32) | uint64_t(words.x);
    for (uint layer = 0; layer < kLayerCount && carried != 0; ++layer)
    {
        uint64_t previous;
        InterlockedMax(gLayers[layer], carried, previous);
        // 層に残ったのは max(previous, carried)。小さい方を次の層へ持っていく。
        carried = min(previous, carried);
    }
    GroupMemoryBarrierWithGroupSync();

    if (groupIndex < kLayerCount)
    {
        RWByteAddressBuffer result = (DescriptorHandle<RWByteAddressBuffer>)gHairLayerTest.resultUav;
        const uint64_t value = gLayers[groupIndex];
        result.Store2(groupIndex * 8, uint2(uint(value & 0xFFFFFFFFull), uint(value >> 32)));
    }
}
