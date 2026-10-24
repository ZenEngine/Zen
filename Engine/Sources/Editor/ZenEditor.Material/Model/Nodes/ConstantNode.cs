using System.ComponentModel;
using ZenEditor.Core.Serialization;
using ZenEditor.Material.Compiler;

namespace ZenEditor.Material.Model.Nodes
{
    /// <summary>定数スカラ。出力のみ。<see cref="Value"/> は DetailPanel で編集する。</summary>
    [ZnClass]
    public sealed class ConstantNode : MaterialNode
    {
        public ConstantNode() => AddOutput("Out", MaterialValueType.Float1);

        public override string Title => "Constant";

        [DisplayName("Value")]
        [Category("Constant")]
        [ZnProperty]
        public float Value { get; set; }

        public override MaterialExpr Lower(IMaterialLowering lowering) =>
            new ConstantExpr(Value) { Source = this };
    }
}
