// Deferred のライティングパス。フルスクリーン三角形で G-Buffer + 深度を読み、ライトを累積して
// オフスクリーン color へ書く。深度からワールド座標を再構成する(invViewProj)。
import PerView;

// b0: ルート32bit定数。C++ DeferredLightingPushConstants と一致させること。
cbuffer LightingPushConstants : register(b0)
{
    uint gBaseColorIndex;   // G-Buffer0 SRV(RGBA8 albedo)
    uint gNormalIndex;      // G-Buffer1 SRV(RG16F oct 法線)
    uint gRmIndex;          // G-Buffer2 SRV(RG8 roughness/metallic)
    uint gDepthIndex;       // 深度 SRV(R32_Float, reverse-Z)
    uint gLightBufferIndex; // GpuLight 配列の SRV(ByteAddressBuffer)
    uint gLightCount;
};

// C++ ZnRenderer/GpuLight.h と一致(48B)。
struct GpuLight
{
    float3 color;
    float intensity;
    float3 direction; // 進行方向(directional)
    uint type;        // 0=directional, 1=point
    float3 position;  // point の位置
    float radius;     // point の減衰半径
};

GpuLight LoadLight(uint bufferIndex, uint index)
{
    DescriptorHandle<ByteAddressBuffer> handle = (DescriptorHandle<ByteAddressBuffer>)bufferIndex;
    ByteAddressBuffer buffer = handle;
    const uint base = index * 48;
    GpuLight l;
    l.color = asfloat(buffer.Load3(base));
    l.intensity = asfloat(buffer.Load(base + 12));
    l.direction = asfloat(buffer.Load3(base + 16));
    l.type = buffer.Load(base + 28);
    l.position = asfloat(buffer.Load3(base + 32));
    l.radius = asfloat(buffer.Load(base + 44));
    return l;
}

float3 OctDecode(float2 f)
{
    f = f * 2.0 - 1.0;
    float3 n = float3(f.x, f.y, 1.0 - abs(f.x) - abs(f.y));
    const float t = saturate(-n.z);
    n.x += n.x >= 0.0 ? -t : t;
    n.y += n.y >= 0.0 ? -t : t;
    return normalize(n);
}

struct VsOut
{
    float4 position : SV_Position;
    float2 uv : TEXCOORD0;
};

[shader("vertex")]
VsOut VsDeferredLighting(uint id : SV_VertexID)
{
    const float2 uv = float2((id << 1) & 2, id & 2);
    VsOut output;
    output.uv = uv;
    output.position = float4(uv * float2(2, -2) + float2(-1, 1), 0, 1);
    return output;
}

[shader("pixel")]
float4 PsDeferredLighting(VsOut input) : SV_Target0
{
    const int2 pixel = int2(input.position.xy);

    DescriptorHandle<Texture2D<float4>> baseHandle = (DescriptorHandle<Texture2D<float4>>)gBaseColorIndex;
    DescriptorHandle<Texture2D<float4>> normalHandle = (DescriptorHandle<Texture2D<float4>>)gNormalIndex;
    DescriptorHandle<Texture2D<float4>> depthHandle = (DescriptorHandle<Texture2D<float4>>)gDepthIndex;
    Texture2D<float4> baseColorTex = baseHandle;
    Texture2D<float4> normalTex = normalHandle;
    Texture2D<float4> depthTex = depthHandle;

    const float depth = depthTex.Load(int3(pixel, 0)).x;
    const float3 baseColor = baseColorTex.Load(int3(pixel, 0)).rgb;

    // reverse-Z: 深度 0 = 遠平面 = ジオメトリ無し。背景はそのまま(クリア色)。
    if (depth <= 0.0)
    {
        return float4(baseColor, 1.0);
    }

    const float3 N = OctDecode(normalTex.Load(int3(pixel, 0)).xy);

    // 深度 + invViewProj でワールド座標を再構成する。
    const float2 ndc = input.uv * float2(2, -2) + float2(-1, 1);
    const float4 clip = float4(ndc, depth, 1.0);
    const float4 worldH = mul(gViewParams.invViewProj, clip);
    const float3 worldPos = worldH.xyz / worldH.w;

    float3 lit = baseColor * 0.03; // 環境光(簡易)
    for (uint i = 0; i < gLightCount; ++i)
    {
        const GpuLight light = LoadLight(gLightBufferIndex, i);
        float3 lightDir;
        float attenuation = 1.0;
        if (light.type == 0u) // directional
        {
            lightDir = normalize(-light.direction);
        }
        else // point
        {
            const float3 toLight = light.position - worldPos;
            const float dist = length(toLight);
            lightDir = toLight / max(dist, 1e-4);
            const float falloff = saturate(1.0 - dist / max(light.radius, 1e-4));
            attenuation = falloff * falloff;
        }
        const float ndotl = saturate(dot(N, lightDir));
        lit += baseColor * light.color * (light.intensity * ndotl * attenuation);
    }

    return float4(lit, 1.0);
}
