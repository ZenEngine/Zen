using System.ComponentModel;
using System.Text;
using ZenEditor.Core.Serialization;
using ZenEditor.Material.Compiler;

namespace ZenEditor.Material.Model.Nodes
{
    // ===== 丸め・剰余・段差 =====

    /// <summary>切り捨て floor(X)。</summary>
    [ZnClass]
    public sealed class FloorNode : UnaryFunctionNode { protected override string Function => "floor"; public override string Title => "Floor"; }

    /// <summary>切り上げ ceil(X)。</summary>
    [ZnClass]
    public sealed class CeilNode : UnaryFunctionNode { protected override string Function => "ceil"; public override string Title => "Ceil"; }

    /// <summary>剰余 fmod(A, B)(符号は A に従う)。</summary>
    [ZnClass]
    public sealed class FmodNode : BinaryFunctionNode
    {
        public FmodNode() : base(1f) { }
        protected override string Function => "fmod";
        public override string Title => "Fmod";
    }

    /// <summary>段差 step(A, B) = B ≥ A なら 1、それ以外は 0(A = しきい値)。</summary>
    [ZnClass]
    public sealed class StepNode : BinaryFunctionNode
    {
        protected override string Function => "step";
        public override string Title => "Step";
    }

    // ===== 成分の取り出しと結合 =====

    /// <summary>
    /// 成分の取り出し(R / G / B / A のうち印を付けたものを順に並べる)。1 つも付いていない・入力に無い成分を選んだらエラー。
    /// </summary>
    [ZnClass]
    public sealed class ComponentMaskNode : MaterialNode
    {
        private readonly NodePin _in;

        public ComponentMaskNode()
        {
            _in = AddInput("In", MaterialValueType.Float4);
            AddOutput("Out", MaterialValueType.Float1);
        }

        public override string Title => "Component Mask";

        [DisplayName("R")][Category("Component Mask")][ZnProperty] public bool R { get; set; } = true;
        [DisplayName("G")][Category("Component Mask")][ZnProperty] public bool G { get; set; } = true;
        [DisplayName("B")][Category("Component Mask")][ZnProperty] public bool B { get; set; }
        [DisplayName("A")][Category("Component Mask")][ZnProperty] public bool A { get; set; }

        public override MaterialExpr Lower(IMaterialLowering l)
        {
            MaterialExpr input = l.LowerInput(_in);
            var mask = new StringBuilder();
            if (R) { mask.Append('r'); }
            if (G) { mask.Append('g'); }
            if (B) { mask.Append('b'); }
            if (A) { mask.Append('a'); }
            if (mask.Length == 0)
            {
                l.Error(this, "Component Mask: 取り出す成分が 1 つも選ばれていません。");
                return new ConstantExpr(0f) { Source = this };
            }
            int available = input.Type.Components();
            int highest = A ? 4 : B ? 3 : G ? 2 : 1;
            if (highest > available)
            {
                l.Error(this, $"Component Mask: 入力は {input.Type}({available} 成分)で、選んだ成分を持っていません。");
                return new ConstantExpr(0f) { Source = this };
            }
            MaterialValueType result = mask.Length switch
            {
                1 => MaterialValueType.Float1,
                2 => MaterialValueType.Float2,
                3 => MaterialValueType.Float3,
                _ => MaterialValueType.Float4,
            };
            // スカラの入力は .r だけを持つ(Slang のスカラは .x/.r で読める)。
            return new SwizzleExpr(input, mask.ToString(), result) { Source = this };
        }
    }

    /// <summary>結合 A の成分の後ろに B の成分を並べる(合計 4 成分まで。例: Float2 + Float1 = Float3)。</summary>
    [ZnClass]
    public sealed class AppendNode : MaterialNode
    {
        private readonly NodePin _a, _b;

        public AppendNode()
        {
            _a = AddInput("A", MaterialValueType.Float1);
            _b = AddInput("B", MaterialValueType.Float1);
            AddOutput("Out", MaterialValueType.Float2);
        }

        public override string Title => "Append";

        public override MaterialExpr Lower(IMaterialLowering l)
        {
            MaterialExpr a = l.LowerInput(_a), b = l.LowerInput(_b);
            int count = a.Type.Components() + b.Type.Components();
            if (count > 4)
            {
                l.Error(this, $"Append: {a.Type} と {b.Type} を結合すると {count} 成分になり、4 を超えます。");
                return new ConstantExpr(0f) { Source = this };
            }
            MaterialValueType result = count switch
            {
                2 => MaterialValueType.Float2,
                3 => MaterialValueType.Float3,
                _ => MaterialValueType.Float4,
            };
            return new CallExpr(result.SlangType(), new[] { a, b }, result) { Source = this };
        }
    }
}
