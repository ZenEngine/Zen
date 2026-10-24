// 選択マスク(VisBuffer 由来)。GPU 生成の植生など、CPU 側に描画 packet が無いインスタンスを
// 選択マスクへ書き込む(Foliage.md M7)。画素の payload → slot → 可視リスト → インスタンス →
// pickingId が選択集合に入っていればマスクを 1 にする。マスクは出力解像度、VisBuffer は描画解像度
// なので座標を比例で写す。
//
// **SelectionOutline.slang とはファイルを分けてある**: 定数バッファのスロットはルートシグネチャに
// b2(パス定数)しか無く、1 ファイルに 2 パスを同居させると両方が b2 を名乗って重複警告になる。
// エントリポイント単位のコンパイルなので実害は出ないが、両方を参照するエントリを足した瞬間に
// 静かに壊れる。パスごとにファイルを分けるのが規約。
import ZnShaders.Scene.MeshletGpuScene; // VisBuffer payload → instance → pickingId

struct SelectionVisMaskConstants
{
    uint visBufferSrv;   // Texture2D<uint>
    uint visibleListSrv; // raw: uint2 {instanceIndex, meshletIndex}
    uint instancesSrv;   // MeshletInstanceGpu 配列
    uint maskUav;        // RWTexture2D<float>(R8_Unorm)

    uint maskWidth;
    uint maskHeight;
    uint visWidth;
    uint visHeight;

    uint selectedCount;  // <= 16
    uint meshesSrv;      // メッシュレコードの表(MeshletMeshGpu 80B)raw SRV。インスタンスの meshIndex で引く
    uint _pad1;
    uint _pad2;
    uint4 selectedIds[4]; // 選択された pickingId(16 個まで)
};
ConstantBuffer<SelectionVisMaskConstants> gSelectionVis : register(b2);

[numthreads(8, 8, 1)]
[shader("compute")]
void CsSelectionMaskFromVisBuffer(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    const uint2 pixel = dispatchThreadId.xy;
    if (pixel.x >= gSelectionVis.maskWidth || pixel.y >= gSelectionVis.maskHeight)
    {
        return;
    }
    const uint2 visPixel = uint2(
        min((pixel.x * gSelectionVis.visWidth) / max(gSelectionVis.maskWidth, 1u), gSelectionVis.visWidth - 1),
        min((pixel.y * gSelectionVis.visHeight) / max(gSelectionVis.maskHeight, 1u), gSelectionVis.visHeight - 1));
    Texture2D<uint> visBuffer = (DescriptorHandle<Texture2D<uint>>)gSelectionVis.visBufferSrv;
    const uint payload = visBuffer.Load(int3(visPixel, 0));
    if (payload == 0)
    {
        return;
    }
    const uint slot = (payload - 1) >> 7;
    const uint2 visible = LoadVisibleListEntry(gSelectionVis.visibleListSrv, slot);
    if (visible.y == kEmptyMeshlet)
    {
        return;
    }
    const MeshletInstanceRecord instance = LoadMeshletInstance(gSelectionVis.instancesSrv, gSelectionVis.meshesSrv, visible.x);
    const uint pickingId = instance.pickingId;
    if (pickingId == 0)
    {
        return;
    }
    bool selected = false;
    [unroll]
    for (uint i = 0; i < 16; ++i)
    {
        const uint id = gSelectionVis.selectedIds[i / 4][i % 4];
        selected = selected || (i < gSelectionVis.selectedCount && id == pickingId);
    }
    if (!selected)
    {
        return;
    }
    RWTexture2D<float> mask = (DescriptorHandle<RWTexture2D<float>>)gSelectionVis.maskUav;
    mask[pixel] = 1.0;
}
