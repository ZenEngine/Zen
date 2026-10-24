// CSM のシャドウ深度パス(depth-only)。G-Buffer 用に収集した DrawPacket を PSO と
// per-view 定数(b1 = カスケードのライト viewProj)だけ差し替えて再実行する。
// そのため push 定数(b0)は MeshGBuffer の MeshPushConstants と**フィールド単位で完全一致**させること
// (packet の push 定数バイト列をそのまま流用する)。マテリアルは読まない(不透明用)。
// Masked マテリアルはこの共通 PSO ではなく、cook 産のマスク discard 入り depth PS
// (MeshMaterialShadowPixelStage<GeneratedMaterial>)を per-draw PSO として使う(MeshFeature が
// packet に shadowPipeline を載せ、パス側 ExecuteShadowPackets が共通 PSO への復帰を行う)。
//
// 深度は**標準 Z(近=0/far=1)**: ortho は深度が線形で reverse-Z の精度優位が無く、
// バイアス符号を一般的な正の規約に保てる。パンケーキングは PSO 側 depthClipEnable=false で行う。
import ZnShaders.Scene.PerView;
import ZnShaders.Scene.MeshVertex;

// b0: MeshGBuffer(ZnShaders.Shading.Material)の MeshPushConstants と同一レイアウト(96B)。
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

struct ShadowVsOut
{
    float4 position : SV_Position;
};

[shader("vertex")]
ShadowVsOut VsShadowDepth(uint vertexId : SV_VertexID)
{
    // bindless 頂点 pull(32B = pos3 + normal3 + uv2)。位置だけ読む。
    DescriptorHandle<ByteAddressBuffer> handle = (DescriptorHandle<ByteAddressBuffer>)gVertexBufferIndex;
    ByteAddressBuffer vertices = handle;
    const uint base = gVertexOffsetBytes + vertexId * kMeshVertexStrideBytes;
    const float3 localPosition = LoadMeshVertexPosition(vertices, base);

    ShadowVsOut output;
    // gViewParams.viewProj = このカスケードのライト viewProj(ShadowPass が transient で供給)。
    output.position = mul(gViewParams.viewProj, mul(gModel, float4(localPosition, 1.0)));
    return output;
}

[shader("pixel")]
void PsShadowDepth(ShadowVsOut input)
{
    // depth-only(SV_Target 無し)。不透明のみなので discard 不要。
}
