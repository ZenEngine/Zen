using ZenEditor.Material.Compiler;
using ZenEditor.Core.Serialization;

namespace ZenEditor.Material.Model.Nodes
{
    /// <summary>2 入力の加算。</summary>
    [ZnClass]
    public sealed class AddNode : MaterialNode, IMathNode
    {
        private readonly NodePin _a;
        private readonly NodePin _b;

        public AddNode()
        {
            _a = AddInput("A", MaterialValueType.Float1);
            _b = AddInput("B", MaterialValueType.Float1, defaultValue: 1.0f);
            AddOutput("Out", MaterialValueType.Float1);
        }

        public override string Title => "Add";

        public override MaterialExpr Lower(IMaterialLowering lowering)
        {
            MaterialExpr a = lowering.LowerInput(_a);
            MaterialExpr b = lowering.LowerInput(_b);
            if (!MaterialTypeRules.TryCombine(a.Type, b.Type, out MaterialValueType type))
            {
                lowering.Error(this, $"Add: 型 {a.Type} と {b.Type} は加算できません。");
            }
            return new BinaryExpr(BinaryOp.Add, a, b, type) { Source = this };
        }
    }
}
