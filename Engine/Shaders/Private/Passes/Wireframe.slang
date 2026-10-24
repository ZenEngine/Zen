// ワイヤフレーム表示(ViewMode::Wireframe)。全ジオメトリを raster.wireframe の PSO で
// 専用 LDR ターゲットへ置き換え描画する(ライティング/ポストは走らない)。
// 頂点フェッチは SelectionMask と同じ bindless raw SRV(kMeshVertexStrideBytes ストライド)。線は深度テストなしの
// 透視型(面に隠れる線も描く=DCC の素のワイヤ表示)。クリック選択は MeshPicking のラインラスタ版。
import ZnShaders.Scene.PerView;
import ZnShaders.Scene.MeshVertex;

// push 定数(b0)。MeshFeature::CollectDrawPackets(Wireframe リスト)が充填する。
cbuffer WireframePushConstants : register(b0)
{
    float4x4 gModel;
    uint gVertexBufferIndex; // bindless 頂点バッファ(raw SRV)
    uint gVertexOffsetBytes;
    uint gSelected;          // 1 = 選択中(線色を選択オレンジにする)
    uint gPad1;
};

struct WireVsOut
{
    float4 position : SV_Position;
};

[shader("vertex")]
WireVsOut VsWireframe(uint vertexId : SV_VertexID)
{
    DescriptorHandle<ByteAddressBuffer> handle = (DescriptorHandle<ByteAddressBuffer>)gVertexBufferIndex;
    ByteAddressBuffer vertices = handle;
    const uint base = gVertexOffsetBytes + vertexId * kMeshVertexStrideBytes; // 量子化 16B ストライド(デコードは LoadMeshVertex)
    const float3 localPosition = LoadMeshVertexPosition(vertices, base);

    WireVsOut output;
    output.position = mul(gViewParams.viewProj, mul(gModel, float4(localPosition, 1.0)));
    return output;
}

[shader("pixel")]
float4 PsWireframe(WireVsOut input) : SV_Target0
{
    // 線色(表示値=sRGB 直書き)。選択中は選択アウトラインと同じオレンジ、非選択は暗背景に映えるシアン系。
    return gSelected != 0
        ? float4(1.0, 0.55, 0.1, 1.0)
        : float4(0.35, 0.78, 0.95, 1.0);
}

