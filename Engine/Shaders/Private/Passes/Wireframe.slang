// ワイヤフレーム表示(ViewMode::Wireframe)。全ジオメトリを raster.wireframe の PSO で
// 専用 LDR ターゲットへ置き換え描画する(ライティング/ポストは走らない)。
// 頂点フェッチは SelectionMask と同じ bindless raw SRV(32B ストライド)。深度は自前 D32
// (reverse-Z Greater)= 隠線は奥の面の線に隠される(UE の Lit 系ワイヤと同じ見え方)。
import ZnShaders.Scene.PerView;
import ZnShaders.Scene.MeshVertex;

// push 定数(b0)。MeshFeature::CollectDrawPackets(Wireframe リスト)が充填する。
cbuffer WireframePushConstants : register(b0)
{
    float4x4 gModel;
    uint gVertexBufferIndex; // bindless 頂点バッファ(raw SRV)
    uint gVertexOffsetBytes;
    uint gPad0;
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
    const uint base = gVertexOffsetBytes + vertexId * kMeshVertexStrideBytes; // 32B ストライド(pos3 + normal3 + uv2)
    const float3 localPosition = LoadMeshVertexPosition(vertices, base);

    WireVsOut output;
    output.position = mul(gViewParams.viewProj, mul(gModel, float4(localPosition, 1.0)));
    return output;
}

[shader("pixel")]
float4 PsWireframe(WireVsOut input) : SV_Target0
{
    return float4(0.35, 0.78, 0.95, 1.0); // 線色(暗背景に映えるシアン系。表示値=sRGB 直書き)
}

// ソリッド深度プリパス(fill=solid・色出力なし)。隠線除去(線は面の深度に GreaterEqual で
// テスト=裏側の線が消える)と GPU ピッキング(ID ラスタの depth EQUAL)の土台になる。
[shader("pixel")]
void PsWireframeDepth(WireVsOut input)
{
}
