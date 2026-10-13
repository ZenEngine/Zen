// 影の受光面の再投影(r.Shadow.Meshlet.Occlusion 2)で、深度に無い受光面(半透明・水面)を受光面の格子へ印すパスの
// VS → PS の受け渡し(Docs/Design/ShadowReceiverReprojectionGpuFit.md §7)。VS はメッシュ(Passes.ShadowReceiverHzb の
// VsReceiverMarkMesh)と川の頂点変位(Passes.RiverForward の VsRiverReceiverMark)の 2 種、PS は Passes.ShadowReceiverHzb の
// PsReceiverMark を共有するので、段の間の署名(要素の並び)をこの 1 か所に置く。
module "ZnShaders.Scene.ShadowReceiverMark";

public struct ShadowReceiverMarkVsOut
{
    public float4 position : SV_Position; // 主ビューの clip(深度テスト = 不透明に隠れた面の画素は印さない)
    public float3 positionWS : TEXCOORD0; // ワールド位置(カスケードのライト空間へ投影する)
};
