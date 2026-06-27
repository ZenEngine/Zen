// 前方シェーディングの最小メッシュシェーダ(Phase 1: cube)。
// - view/proj は PerView(ルートCBV b1, C++ の SetFrameConstants で供給)。
// - model 行列と頂点バッファ参照は push 定数(b0, SetPushConstants)。
// - 頂点は bindless ByteAddressBuffer から pull(stride 32B = position(12)+normal(12)+uv(8))。
import PerView;

// b0: ルート32bit定数(GlobalRootSignature の [0])。C++ MeshForwardPushConstants と一致させること。
cbuffer MeshPushConstants : register(b0)
{
    float4x4 gModel;          // 16 dword
    uint gVertexBufferIndex;  // bindless SRV index
    uint gVertexOffsetBytes;
};

struct VsOut
{
    float4 position : SV_Position;
    float3 normalWorld : NORMAL0;
};

[shader("vertex")]
VsOut VsMeshForward(uint vertexId : SV_VertexID)
{
    DescriptorHandle<ByteAddressBuffer> handle = (DescriptorHandle<ByteAddressBuffer>)gVertexBufferIndex;
    ByteAddressBuffer vertices = handle;
    const uint base = gVertexOffsetBytes + vertexId * 32; // StaticMeshVertex = pos(12)+normal(12)+uv(8)
    const float3 localPosition = asfloat(vertices.Load3(base));
    const float3 localNormal = asfloat(vertices.Load3(base + 12));

    const float4 worldPosition = mul(gModel, float4(localPosition, 1.0));

    VsOut output;
    output.position = mul(gViewParams.viewProj, worldPosition);
    output.normalWorld = mul((float3x3)gModel, localNormal);
    return output;
}

[shader("pixel")]
float4 PsMeshForward(VsOut input) : SV_Target0
{
    const float3 normal = normalize(input.normalWorld);
    const float3 lightDirection = normalize(float3(0.4, 0.8, 0.5));
    const float ndotl = saturate(dot(normal, lightDirection));
    const float3 albedo = float3(0.80, 0.80, 0.85);
    const float3 color = albedo * (0.2 + 0.8 * ndotl);
    return float4(color, 1.0);
}
