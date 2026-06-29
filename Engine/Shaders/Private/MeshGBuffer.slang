// Deferred の G-Buffer 書き込みパス。VS は MeshForward と同じ(bindless 頂点 pull)。
// PS は MRT へ baseColor / 法線(octahedral) / roughness・metallic を書く(ライティングは後段)。
import PerView;

// b0: ルート32bit定数。C++ MeshForwardPushConstants と一致(MeshForward と共有レイアウト)。
cbuffer MeshPushConstants : register(b0)
{
    float4x4 gModel;
    uint gVertexBufferIndex;
    uint gVertexOffsetBytes;
    uint gMaterialBufferIndex;
    uint gMaterialId;
};

// C++ ZnRenderer/GpuMaterial.h と一致(32B)。
struct GpuMaterial
{
    float4 baseColor;
    float roughness;
    float metallic;
    uint albedoTextureIndex;
    uint normalTextureIndex;
};

GpuMaterial LoadGpuMaterial(uint bufferIndex, uint materialId)
{
    DescriptorHandle<ByteAddressBuffer> handle = (DescriptorHandle<ByteAddressBuffer>)bufferIndex;
    ByteAddressBuffer buffer = handle;
    const uint base = materialId * 32;
    GpuMaterial m;
    m.baseColor = asfloat(buffer.Load4(base));
    m.roughness = asfloat(buffer.Load(base + 16));
    m.metallic = asfloat(buffer.Load(base + 20));
    m.albedoTextureIndex = buffer.Load(base + 24);
    m.normalTextureIndex = buffer.Load(base + 28);
    return m;
}

SamplerState gLinearWrap : register(s3);

// 法線を 2 成分へ octahedral 符号化する(RG16F に格納)。
float2 SignNotZero(float2 v)
{
    return float2(v.x >= 0.0 ? 1.0 : -1.0, v.y >= 0.0 ? 1.0 : -1.0);
}

float2 OctEncode(float3 n)
{
    n /= (abs(n.x) + abs(n.y) + abs(n.z));
    float2 e = (n.z >= 0.0) ? n.xy : ((1.0 - abs(n.yx)) * SignNotZero(n.xy));
    return e * 0.5 + 0.5;
}

struct VsOut
{
    float4 position : SV_Position;
    float3 normalWorld : NORMAL0;
    float2 uv : TEXCOORD0;
};

[shader("vertex")]
VsOut VsMeshGBuffer(uint vertexId : SV_VertexID)
{
    DescriptorHandle<ByteAddressBuffer> handle = (DescriptorHandle<ByteAddressBuffer>)gVertexBufferIndex;
    ByteAddressBuffer vertices = handle;
    const uint base = gVertexOffsetBytes + vertexId * 32;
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

struct GBufferOut
{
    float4 baseColor : SV_Target0; // RGBA8 : アルベド
    float2 normal : SV_Target1;    // RG16F : octahedral 法線
    float2 rm : SV_Target2;        // RG8   : roughness, metallic
};

[shader("pixel")]
GBufferOut PsMeshGBuffer(VsOut input)
{
    const GpuMaterial material = LoadGpuMaterial(gMaterialBufferIndex, gMaterialId);

    float3 albedo = material.baseColor.rgb;
    if (material.albedoTextureIndex != 0xFFFFFFFF)
    {
        DescriptorHandle<Texture2D<float4>> texHandle = (DescriptorHandle<Texture2D<float4>>)material.albedoTextureIndex;
        Texture2D<float4> albedoTex = texHandle;
        albedo *= albedoTex.Sample(gLinearWrap, input.uv).rgb;
    }

    const float3 normal = normalize(input.normalWorld);

    GBufferOut o;
    o.baseColor = float4(albedo, 1.0);
    o.normal = OctEncode(normal);
    o.rm = float2(material.roughness, material.metallic);
    return o;
}
