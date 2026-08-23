// ポイントライトシャドウの距離マップパス。ライト位置からの正規化距離(length/range)を R16F へ書く。
// 6 面(90°FoV)ぶん描き、ライティング側は方向から面を選んで手動比較する(行列を定数に持たない)。
// push 定数(b0)は MeshGBuffer の MeshPushConstants と**完全一致**(G-Buffer packet を再利用するため)。
// 面ごとの viewProj は b1(gViewParams.viewProj)で supply(ShadowDepth と同じ transient 方式)。
import ZnShaders.Scene.PerView;
import ZnShaders.Scene.MeshVertex;

cbuffer MeshPushConstants : register(b0)
{
    float4x4 gModel;
    uint gVertexBufferIndex;   // bindless 頂点バッファ(raw SRV)
    uint gVertexOffsetBytes;
    uint gMaterialBufferIndex; // 未使用(レイアウト一致のため保持)
    uint gMaterialParamOffset; // 未使用(同上)
    float gTimeSeconds;        // 未使用(同上。Masked 用 cook 産 PS はこれを SurfaceContext.time に読む)
    float3 _pad0;
};

// パス定数(b2)。C++ は生成ミラー(gShadowDistanceCB)を充填する。
struct ShadowDistancePassConstants
{
    float3 lightPosition; // ライトのワールド位置
    float invRange;       // 1 / 減衰半径(距離の正規化)
};
ConstantBuffer<ShadowDistancePassConstants> gShadowDistance : register(b2);

struct ShadowDistanceVsOut
{
    float4 position : SV_Position;
    float3 worldPos : TEXCOORD0;
};

[shader("vertex")]
ShadowDistanceVsOut VsShadowDistance(uint vertexId : SV_VertexID)
{
    DescriptorHandle<ByteAddressBuffer> handle = (DescriptorHandle<ByteAddressBuffer>)gVertexBufferIndex;
    ByteAddressBuffer vertices = handle;
    const uint base = gVertexOffsetBytes + vertexId * kMeshVertexStrideBytes; // 32B = pos3 + normal3 + uv2
    const float3 localPosition = LoadMeshVertexPosition(vertices, base);

    ShadowDistanceVsOut output;
    const float4 worldPos = mul(gModel, float4(localPosition, 1.0));
    output.position = mul(gViewParams.viewProj, worldPos); // 面ごとの 90° 透視(標準 Z)
    output.worldPos = worldPos.xyz;
    return output;
}

[shader("pixel")]
float PsShadowDistance(ShadowDistanceVsOut input) : SV_Target0
{
    return length(input.worldPos - gShadowDistance.lightPosition) * gShadowDistance.invRange;
}
