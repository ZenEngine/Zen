// オブジェクトピッキングのエンティティ ID パス。メッシュを R32_Uint ターゲットへ pickingId で描き
// (0 = 何もない)、CsPickingExtract がカーソル位置の 1 texel を 4B バッファへ抽出する
// (C++ 側が readback リングへコピーして N フレーム後に読む)。
// ピック要求があるフレームだけ実行するオンデマンドパス。ID はインスタンス単位の永続データなので、
// 将来メッシュレット/GPU-driven 化しても「per-instance の pickingId を同じターゲットへ書く」だけで互換。
// フル解像度 ID バッファは将来の矩形(マーキー)選択にもそのまま使える。
import ZnShaders.Scene.PerView;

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
    const uint base = gVertexOffsetBytes + vertexId * 32; // 32B ストライド(pos3 + normal3 + uv2)
    const float3 localPosition = asfloat(vertices.Load3(base));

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

struct PickingExtractConstants
{
    uint idTextureIndex; // ID ターゲット(Texture2D<uint>)の SRV
    uint outputUavIndex; // 4B raw バッファ(RWByteAddressBuffer)の UAV
    uint pickX;
    uint pickY;
};
ConstantBuffer<PickingExtractConstants> gPickingExtract : register(b2);

[numthreads(1, 1, 1)]
[shader("compute")]
void CsPickingExtract()
{
    DescriptorHandle<Texture2D<uint>> idHandle = (DescriptorHandle<Texture2D<uint>>)gPickingExtract.idTextureIndex;
    Texture2D<uint> idTexture = idHandle;
    const uint pickingId = idTexture.Load(int3(int(gPickingExtract.pickX), int(gPickingExtract.pickY), 0));

    DescriptorHandle<RWByteAddressBuffer> outHandle = (DescriptorHandle<RWByteAddressBuffer>)gPickingExtract.outputUavIndex;
    RWByteAddressBuffer output = outHandle;
    output.Store(0, pickingId);
}
