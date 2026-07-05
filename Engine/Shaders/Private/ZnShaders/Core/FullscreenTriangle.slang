// フルスクリーン三角形(VB 無し・Draw(3))の共通頂点ロジック。
// clip 空間を覆う 1 枚の三角形を SV_VertexID から生成する(uv は [0,2] 域まで伸びるが画面内は [0,1])。
// 各シェーダの VS エントリは PSO の都合上ファイルごとに必要なので、本体だけをここへ集約する。
// エントリ側は vertex シェーダ属性を付けた 1 行関数で MakeFullscreenTriangleVertex(id) を返すだけにする
// (注意: このコメントに属性の実例を書くと ZenShaderBuild のエントリ探索がコメントごと拾ってしまう)。
module "ZnShaders.Core.FullscreenTriangle";

public struct FullscreenVsOut
{
    public float4 position : SV_Position;
    public float2 uv : TEXCOORD0;
};

public FullscreenVsOut MakeFullscreenTriangleVertex(uint vertexId)
{
    const float2 uv = float2((vertexId << 1) & 2, vertexId & 2);
    FullscreenVsOut output;
    output.uv = uv;
    output.position = float4(uv * float2(2, -2) + float2(-1, 1), 0, 1);
    return output;
}
