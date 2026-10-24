using ZenEditor.Core.Serialization;
using ZenEditor.Material.Compiler;

namespace ZenEditor.Material.Model.Nodes
{
    /// <summary>
    /// 画素のワールド座標(m・Float3)。出力のみ。<c>ctx.positionWS</c> を出す。三平面投影・高さによる塗り分けなどに使う。
    /// 表面の評価とマスクで使える。頂点段(Position Offset)では使えない(コンパイルエラー)。
    /// レイトレのヒット面を焼くとき(Docs/Design/RtSurfaceBake.md)は中立の値(原点)で評価される。
    /// </summary>
    [ZnClass]
    public sealed class WorldPositionNode : MaterialNode
    {
        public WorldPositionNode() => AddOutput("XYZ", MaterialValueType.Float3);

        public override string Title => "World Position";

        public override MaterialExpr Lower(IMaterialLowering lowering) =>
            new WorldPositionExpr { Source = this };
    }

    /// <summary>
    /// 画素からカメラへ向かう単位ベクトル(ワールド空間・Float3)。出力のみ。<c>ctx.viewDirWS</c> を出す。
    /// フレネル(<c>pow(1 - |dot(視線, 法線)|, k)</c>)などに使う。表面の評価だけで使え、マスク・頂点段では使えない
    /// (影の段では視点が定まらないため。コンパイルエラー)。
    /// </summary>
    [ZnClass]
    public sealed class ViewDirectionNode : MaterialNode
    {
        public ViewDirectionNode() => AddOutput("XYZ", MaterialValueType.Float3);

        public override string Title => "View Direction";

        public override MaterialExpr Lower(IMaterialLowering lowering) =>
            new ViewDirectionExpr { Source = this };
    }

    /// <summary>
    /// 補間した頂点法線(ワールド空間・単位・Float3)。出力のみ。法線マップを掛ける前の値で、両面の裏側は視線側へ反転済み。
    /// 表面の評価だけで使え、マスク・頂点段では使えない(コンパイルエラー)。
    /// </summary>
    [ZnClass]
    public sealed class VertexNormalNode : MaterialNode
    {
        public VertexNormalNode() => AddOutput("XYZ", MaterialValueType.Float3);

        public override string Title => "Vertex Normal";

        public override MaterialExpr Lower(IMaterialLowering lowering) =>
            new VertexNormalExpr { Source = this };
    }
}
