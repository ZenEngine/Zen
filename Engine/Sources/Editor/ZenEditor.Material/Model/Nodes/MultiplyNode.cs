using ZenEditor.Material.Compiler;
using ZenEditor.Core.Serialization;

namespace ZenEditor.Material.Model.Nodes
{
    /// <summary>2 入力の乗算。</summary>
    [ZnClass]
    public sealed class MultiplyNode : MaterialNode, IMathNode
    {
        private readonly NodePin _a;
        private readonly NodePin _b;

        public MultiplyNode()
        {
            _a = AddInput("A", MaterialValueType.Float1, defaultValue: 1.0f);
            _b = AddInput("B", MaterialValueType.Float1, defaultValue: 1.0f);
            AddOutput("Out", MaterialValueType.Float1);
        }

        public override string Title => "Multiply";

        public override MaterialExpr Lower(IMaterialLowering lowering)
        {
            MaterialExpr a = lowering.LowerInput(_a);
            MaterialExpr b = lowering.LowerInput(_b);
            if (!MaterialTypeRules.TryCombine(a.Type, b.Type, out MaterialValueType type))
            {
                lowering.Error(this, $"Multiply: 型 {a.Type} と {b.Type} は乗算できません。");
            }
            return new BinaryExpr(BinaryOp.Multiply, a, b, type) { Source = this };
        }
    }
}
