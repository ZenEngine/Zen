using System.ComponentModel;
using CommunityToolkit.Mvvm.ComponentModel;
using ZenEditor.Core.Serialization;
using ZenEditor.Material.Compiler;

namespace ZenEditor.Material.Model.Nodes
{
    /// <summary>Transform Position / Transform Vector の向き。</summary>
    public enum ObjectTransformDirection
    {
        WorldToObject = 0,
        ObjectToWorld = 1,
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
            return new ObjectTransformExpr(input, IsPosition, Direction == ObjectTransformDirection.WorldToObject) { Source = this };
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
        public override string Title => Direction == ObjectTransformDirection.WorldToObject
            ? "Transform Vector (World → Object)" : "Transform Vector (Object → World)";

        protected override bool IsPosition => false;
    }
}
