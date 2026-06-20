using ZenEditor.MaterialEditor.Compiler;
using ZenEditor.Reflection.Config;

namespace ZenEditor.MaterialEditor.Model.Nodes
{
    /// <summary>定数スカラ。出力のみ。<see cref="Value"/> は DetailPanel で編集する([Config])。</summary>
    public sealed class ConstantNode : MaterialNode
    {
        public ConstantNode() => AddOutput("Out", MaterialValueType.Float1);

        public override string Title => "Constant";

        [Config(DisplayName = "Value", Category = "Constant")]
        public float Value { get; set; }

        public override MaterialExpr Lower(IMaterialLowering lowering) =>
            new ConstantExpr(Value) { Source = this };
    }
}
