// オブジェクトピッキングのエンティティ ID パス。メッシュを R32_Uint ターゲットへ pickingId で描き
// (0 = 何もない)、CsPickingExtract がカーソル位置の 1 texel を 4B バッファへ抽出する
// (C++ 側が readback リングへコピーして N フレーム後に読む)。
// ピック要求があるフレームだけ実行するオンデマンドパス。ID はインスタンス単位の永続データなので、
// 将来メッシュレット/GPU-driven 化しても「per-instance の pickingId を同じターゲットへ書く」だけで互換。
// フル解像度 ID バッファは将来の矩形(マーキー)選択にもそのまま使える。
import ZnShaders.Scene.PerView;
import ZnShaders.Scene.MeshVertex;

// push 定数(b0)。MeshPushConstants と同じ 80B だが末尾 2 フィールドを pickingId 用に転用する
// (専用収集 MeshFeature::CollectPickingPackets が充填する)。
cbuffer PickingPushConstants : register(b0)
{
    float4x4 gModel;
    uint gVertexBufferIndex; // bindless 頂点バッファ(raw SRV)
    uint gVertexOffsetBytes;
    uint gPickingId;         // このインスタンスの ID(0 = 無効。binder が採番)
    uint gPad0;
};

struct PickingVsOut
{
    float4 position : SV_Position;
};

[shader("vertex")]
PickingVsOut VsMeshPicking(uint vertexId : SV_VertexID)
{
    DescriptorHandle<ByteAddressBuffer> handle = (DescriptorHandle<ByteAddressBuffer>)gVertexBufferIndex;
    ByteAddressBuffer vertices = handle;
    const uint base = gVertexOffsetBytes + vertexId * kMeshVertexStrideBytes; // 量子化 16B ストライド(デコードは LoadMeshVertex)
    const float3 localPosition = LoadMeshVertexPosition(vertices, base);

    PickingVsOut output;
    output.position = mul(gViewParams.viewProj, mul(gModel, float4(localPosition, 1.0)));
    return output;
}

[shader("pixel")]
uint PsMeshPicking(PickingVsOut input) : SV_Target0
{
    return gPickingId;
}

// ---- 1 texel 抽出 CS。ID ターゲットの (pickX, pickY) を 4B raw バッファへ書く。 ----
// フル解像度ターゲットの readback(数 MB×リング)を避け、4B だけを CopyBuffer でリングへ送るための橋渡し。
//
// **VisBuffer フォールバック**: メッシュレット経路のインスタンスは ID 再ラスタに提出されない
// (深度 EQUAL が DAG 簡約/MS 変換式差で成立しないため)。その画素は VisBuffer payload →
// 可視リスト → インスタンスレコードの pickingId を直引きする。優先順位は **ID ラスタが先**:
// ID != 0 はレガシー面が深度一致で最前面にいる証明。payload はレガシーに隠れたメッシュレットが
// 残留し得る(VisBuffer はレガシー追記で更新されない)ので後段の判定にのみ使う。
import ZnShaders.Scene.MeshletGpuScene;

struct PickingExtractConstants
{
    uint idTextureIndex; // ID ターゲット(Texture2D<uint>)の SRV
    uint outputUavIndex; // 4B raw バッファ(RWByteAddressBuffer)の UAV
    uint pickX;
    uint pickY;

    uint visBufferSrv;        // VisBuffer(R32_UINT payload)。0xFFFFFFFF = メッシュレット経路なし
    uint visibleListSrv;      // 可視リスト {instanceIndex, meshletIndex}(payload の slot が引く方=詰め後)
    uint meshletInstancesSrv; // MeshletInstanceGpu 配列(80B)
    uint pickRadiusPx;        // 近傍探索半径(px)。0 = 1 texel 厳密(面ピック)。ワイヤ線ピックの許容用

    uint meshletMeshesSrv;    // メッシュレコードの表(MeshletMeshGpu 80B)raw SRV。インスタンスの meshIndex で引く
    uint _pad0;
    uint _pad1;
    uint _pad2;
};
ConstantBuffer<PickingExtractConstants> gPickingExtract : register(b2);

[numthreads(1, 1, 1)]
[shader("compute")]
void CsPickingExtract()
{
    DescriptorHandle<Texture2D<uint>> idHandle = (DescriptorHandle<Texture2D<uint>>)gPickingExtract.idTextureIndex;
    Texture2D<uint> idTexture = idHandle;
    uint pickingId = idTexture.Load(int3(int(gPickingExtract.pickX), int(gPickingExtract.pickY), 0));

    // ワイヤ線ピック(pickRadiusPx > 0): カーソル texel が 0 なら近傍窓を走査し、クリック点に
    // 最も近い非ゼロ ID を採る(1px の線を厳密に踏まなくても当たる = DCC のピック許容)。
    // 範囲外 Load は 0 を返す(D3D 規定)ので端クランプは不要。
    if (pickingId == 0 && gPickingExtract.pickRadiusPx != 0)
    {
        const int radius = int(gPickingExtract.pickRadiusPx);
        uint bestDistSq = 0xFFFFFFFF;
        for (int dy = -radius; dy <= radius; ++dy)
        {
            for (int dx = -radius; dx <= radius; ++dx)
            {
                const uint id = idTexture.Load(
                    int3(int(gPickingExtract.pickX) + dx, int(gPickingExtract.pickY) + dy, 0));
                if (id != 0)
                {
                    const uint distSq = uint(dx * dx + dy * dy);
                    if (distSq < bestDistSq)
                    {
                        bestDistSq = distSq;
                        pickingId = id;
                    }
                }
            }
        }
    }

    // メッシュレット経路のフォールバック(ID ラスタが 0 のときだけ)。
    if (pickingId == 0 && gPickingExtract.visBufferSrv != 0xFFFFFFFF)
    {
        DescriptorHandle<Texture2D<uint>> visHandle = (DescriptorHandle<Texture2D<uint>>)gPickingExtract.visBufferSrv;
        Texture2D<uint> visBuffer = visHandle;
        const uint payload = visBuffer.Load(int3(int(gPickingExtract.pickX), int(gPickingExtract.pickY), 0));
        if (payload != 0) // 0 = 無効(クリア値)。エンコードは ((slot<<7)|tri)+1
        {
            const uint slot = (payload - 1) >> 7;
            const uint2 visible = LoadVisibleListEntry(gPickingExtract.visibleListSrv, slot);
            if (visible.y != kEmptyMeshlet)
            {
                const MeshletInstanceRecord instance =
                    LoadMeshletInstance(gPickingExtract.meshletInstancesSrv, gPickingExtract.meshletMeshesSrv, visible.x);
                pickingId = instance.pickingId;
            }
        }
    }

    DescriptorHandle<RWByteAddressBuffer> outHandle = (DescriptorHandle<RWByteAddressBuffer>)gPickingExtract.outputUavIndex;
    RWByteAddressBuffer output = outHandle;
    output.Store(0, pickingId);
}
