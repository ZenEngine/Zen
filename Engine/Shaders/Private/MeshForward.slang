// 前方シェーディングの最小メッシュシェーダ(Phase 1: cube)。
// - view/proj は PerView(ルートCBV b1, C++ の SetFrameConstants で供給)。
// - model 行列と頂点バッファ参照は push 定数(b0, SetPushConstants)。
// - 頂点は bindless ByteAddressBuffer から pull(stride 32B = position(12)+normal(12)+uv(8))。
import PerView;

// b0: ルート32bit定数(GlobalRootSignature の [0])。C++ MeshForwardPushConstants と一致させること。
cbuffer MeshPushConstants : register(b0)
{
    float4x4 gModel;            // 16 dword
    uint gVertexBufferIndex;    // bindless SRV index(頂点)
    uint gVertexOffsetBytes;
    uint gMaterialBufferIndex;  // bindless SRV index(GpuMaterial 配列)
    uint gMaterialId;           // この submesh が引くマテリアル(= materialSlot)
};

// C++ ZnRenderer/GpuMaterial.h と **完全一致**させること(32B)。
struct GpuMaterial
{
    float4 baseColor;        // +0
    float roughness;         // +16
    float metallic;          // +20
    uint albedoTextureIndex; // +24(無効=0xFFFFFFFF)
    uint normalTextureIndex; // +28
};

// bindless マテリアルバッファから materialId でレコードを pull する(ByteAddressBuffer)。
GpuMaterial LoadGpuMaterial(uint bufferIndex, uint materialId)
{
    DescriptorHandle<ByteAddressBuffer> handle = (DescriptorHandle<ByteAddressBuffer>)bufferIndex;
    ByteAddressBuffer buffer = handle;
    const uint base = materialId * 32; // GpuMaterial = 32B
    GpuMaterial m;
    m.baseColor = asfloat(buffer.Load4(base));
    m.roughness = asfloat(buffer.Load(base + 16));
    m.metallic = asfloat(buffer.Load(base + 20));
    m.albedoTextureIndex = buffer.Load(base + 24);
    m.normalTextureIndex = buffer.Load(base + 28);
    return m;
}

// GlobalRootSignature の静的サンプラ s3 = LinearWrap([[rhi-v2-architecture]] の StaticSampler)。
SamplerState gLinearWrap : register(s3);

struct VsOut
{
    float4 position : SV_Position;
    float3 normalWorld : NORMAL0;
    float2 uv : TEXCOORD0;
};

[shader("vertex")]
VsOut VsMeshForward(uint vertexId : SV_VertexID)
{
    DescriptorHandle<ByteAddressBuffer> handle = (DescriptorHandle<ByteAddressBuffer>)gVertexBufferIndex;
    ByteAddressBuffer vertices = handle;
    const uint base = gVertexOffsetBytes + vertexId * 32; // StaticMeshVertex = pos(12)+normal(12)+uv(8)
    const float3 localPosition = asfloat(vertices.Load3(base));
    const float3 localNormal = asfloat(vertices.Load3(base + 12));
    const float2 uv = asfloat(vertices.Load2(base + 24));

    const float4 worldPosition = mul(gModel, float4(localPosition, 1.0));

    VsOut output;
    output.position = mul(gViewParams.viewProj, worldPosition);
    output.normalWorld = mul((float3x3)gModel, localNormal);
    output.uv = uv;
    return output;
}

[shader("pixel")]
float4 PsMeshForward(VsOut input) : SV_Target0
{
    const GpuMaterial material = LoadGpuMaterial(gMaterialBufferIndex, gMaterialId);

    // albedo: テクスチャが割り当てられていれば bindless サンプリング × baseColor、無ければ baseColor のみ。
    float3 albedo = material.baseColor.rgb;
    if (material.albedoTextureIndex != 0xFFFFFFFF)
    {
        DescriptorHandle<Texture2D<float4>> texHandle = (DescriptorHandle<Texture2D<float4>>)material.albedoTextureIndex;
        Texture2D<float4> albedoTex = texHandle;
        albedo *= albedoTex.Sample(gLinearWrap, input.uv).rgb;
    }

    const float3 normal = normalize(input.normalWorld);
    const float3 lightDirection = normalize(float3(0.4, 0.8, 0.5));
    const float ndotl = saturate(dot(normal, lightDirection));
    const float3 color = albedo * (0.2 + 0.8 * ndotl);
    return float4(color, 1.0);
}
