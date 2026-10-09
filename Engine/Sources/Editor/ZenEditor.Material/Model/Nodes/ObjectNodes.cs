using System.ComponentModel;
using CommunityToolkit.Mvvm.ComponentModel;
using ZenEditor.Core.Serialization;
using ZenEditor.Material.Compiler;

namespace ZenEditor.Material.Model.Nodes
{
    /// <summary>
    /// Transform Position / Transform Vector の向き。接線空間(WorldToTangent / TangentToWorld)は Transform Vector だけ
    /// (位置の接線空間は意味を持たない)。接線フレームは法線マップと同じ(MikkTSpace 頂点接線、無ければ cotangent frame)。
    /// </summary>
    public enum ObjectTransformDirection
    {
        WorldToObject = 0,
        ObjectToWorld = 1,
        WorldToTangent = 2,
        TangentToWorld = 3,
    }

    /// <summary>
    /// オブジェクトの原点のワールド位置(m・Float3。行列の平行移動)。出力のみ。範囲の中心ではない(Docs/Design/MaterialObjectContext.md)。
    /// 表面の評価と頂点段(Position Offset)で使える。Opacity Mask では使えない(コンパイルエラー)。
    /// 粒子では原点、レイトレのヒット面を焼くときは中立の値(原点)。
    /// </summary>
    [ZnClass]
    public sealed class ObjectPositionNode : MaterialNode
    {
        public ObjectPositionNode() => AddOutput("XYZ", MaterialValueType.Float3);

        public override string Title => "Object Position";

        public override MaterialExpr Lower(IMaterialLowering lowering) =>
            new ObjectPositionExpr { Source = this };
    }

    /// <summary>
    /// メッシュのローカルの軸平行の範囲(未変形・LOD に依らない。スケール前)。出力 Center / Extent(半分の大きさ)。
    /// ラスタは描画ごとの定数、VisBuffer はメッシュの記録から。スキンは未変形の範囲(ボーンで動いた後の範囲ではない)。
    /// 水・粒子・レイトレの焼きでは 0。Extent で割る式は 0 除算に注意。Opacity Mask では使えない。
    /// </summary>
    [ZnClass]
    public sealed class ObjectBoundsNode : MaterialNode
    {
        private readonly NodePin _extent;

        public ObjectBoundsNode()
        {
            // 出力順は保存済みグラフのピン index 互換のため末尾追加のみ。
            AddOutput("Center", MaterialValueType.Float3);
            _extent = AddOutput("Extent", MaterialValueType.Float3);
        }

        public override string Title => "Object Bounds";

        public override MaterialExpr Lower(IMaterialLowering lowering) =>
            new ObjectContextExpr("objectBoundsCenter", MaterialValueType.Float3, Title, allowVertex: true) { Source = this };

        public override MaterialExpr LowerOutput(NodePin outputPin, MaterialExpr baseExpr) =>
            outputPin == _extent
                ? new ObjectContextExpr("objectBoundsExtent", MaterialValueType.Float3, Title, allowVertex: true) { Source = this }
                : baseExpr;
    }

    /// <summary>
    /// インスタンスごとの乱数(0〜1。フレームをまたいで変わらない)。同じ個体はラスタと VisBuffer で同じ値。
    /// 種は個体の識別子から(配置した個体 = entity、散布 = ワールド位置)。水・粒子・レイトレの焼きでは 0。Opacity Mask では使えない。
    /// </summary>
    [ZnClass]
    public sealed class PerInstanceRandomNode : MaterialNode
    {
        public PerInstanceRandomNode() => AddOutput("Random", MaterialValueType.Float1);

        public override string Title => "Per-Instance Random";

        public override MaterialExpr Lower(IMaterialLowering lowering) =>
            new ObjectContextExpr("instanceRandom", MaterialValueType.Float1, Title, allowVertex: true) { Source = this };
    }

    /// <summary>
    /// 画面の露出(線形。自動露出の結果を含む)と、その逆数。発光に Inverse を掛けると露出に依らない明るさで見える。
    /// 描画時点では**前フレームの確定値**(今のフレームの自動露出はマテリアルの結果から求めるため)= 露出が変わる間は 1 フレーム遅れる。
    /// 影の段・レイトレの焼きでは 1。Opacity Mask・頂点段では使えない。
    /// </summary>
    [ZnClass]
    public sealed class ExposureNode : MaterialNode
    {
        private readonly NodePin _inverse;

        public ExposureNode()
        {
            AddOutput("Exposure", MaterialValueType.Float1);
            _inverse = AddOutput("Inverse", MaterialValueType.Float1);
        }

        public override string Title => "Exposure";

        public override MaterialExpr Lower(IMaterialLowering lowering) =>
            new ObjectContextExpr("exposure", MaterialValueType.Float1, Title, allowVertex: false) { Source = this };

        public override MaterialExpr LowerOutput(NodePin outputPin, MaterialExpr baseExpr) =>
            outputPin == _inverse
                ? new ObjectContextExpr("inverseExposure", MaterialValueType.Float1, Title, allowVertex: false) { Source = this }
                : baseExpr;
    }

    /// <summary>ワールド ⇔ オブジェクトの変換の共通部(入力 Float3。スカラは 3 成分へ広げる)。</summary>
    public abstract partial class ObjectTransformNodeBase : MaterialNode
    {
        private readonly NodePin _in;

        protected ObjectTransformNodeBase()
        {
            _in = AddInput("In", MaterialValueType.Float3);
            AddOutput("Out", MaterialValueType.Float3);
        }

        /// <summary>変換の向き(既定 = ワールド → オブジェクト)。</summary>
        [ObservableProperty]
        [DisplayName("Direction")]
        [Category("Transform")]
        [ZnProperty]
        public partial ObjectTransformDirection Direction { get; set; }

        protected abstract bool IsPosition { get; }

        public override MaterialExpr Lower(IMaterialLowering l)
        {
            MaterialExpr input = l.LowerInput(_in);
            if (input.Type == MaterialValueType.Float1)
            {
                input = new ConvertExpr(input, MaterialValueType.Float3) { Source = this };
            }
            else if (input.Type != MaterialValueType.Float3)
            {
                l.Error(this, $"{Title}: 入力は Float3 が要ります({input.Type} が来ました)。");
                return new ConstantExpr(0f) { Source = this };
            }
            bool tangent = Direction is ObjectTransformDirection.WorldToTangent or ObjectTransformDirection.TangentToWorld;
            if (tangent && IsPosition)
            {
                l.Error(this, $"{Title}: 位置は接線空間へ変換できません(方向は Transform Vector を使ってください)。");
                return new ConstantExpr(0f) { Source = this };
            }
            return new ObjectTransformExpr(input, IsPosition,
                Direction is ObjectTransformDirection.WorldToObject or ObjectTransformDirection.WorldToTangent, tangent) { Source = this };
        }
    }

    /// <summary>
    /// 位置の変換(平行移動込み)。ワールド → オブジェクトは行列の一般の逆(非一様・負のスケール・せん断も可。ゼロスケールでは 0)。
    /// スキンではモデル行列の逆であり、ボーンの変形は戻らない。使える段は <see cref="ObjectPositionNode"/> と同じ。
    /// </summary>
    [ZnClass]
    public sealed partial class TransformPositionNode : ObjectTransformNodeBase
    {
        public override string Title => Direction == ObjectTransformDirection.WorldToObject
            ? "Transform Position (World → Object)" : "Transform Position (Object → World)";

        protected override bool IsPosition => true;
    }

    /// <summary>方向・長さの変換(3×3 だけ。正規化しない = スケールが掛かる)。法線の変換ではない。</summary>
    [ZnClass]
    public sealed partial class TransformVectorNode : ObjectTransformNodeBase
    {
        public override string Title => Direction switch
        {
            ObjectTransformDirection.WorldToObject => "Transform Vector (World → Object)",
            ObjectTransformDirection.ObjectToWorld => "Transform Vector (Object → World)",
            ObjectTransformDirection.WorldToTangent => "Transform Vector (World → Tangent)",
            _ => "Transform Vector (Tangent → World)",
        };

        protected override bool IsPosition => false;
    }
}
