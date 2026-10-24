using ZenEditor.Material.Compiler;
using ZenEditor.Core.Serialization;

namespace ZenEditor.Material.Model.Nodes
{
    /// <summary>
    /// 配線の中継点(Reroute / Knot)。1 入力 1 出力で、コンパイル時は入力をそのまま通す(パススルー)。
    /// 見た目は小さなドット(KnotNode)で描画する。
    /// </summary>
    [ZnClass]
    public sealed class RerouteNode : MaterialNode
    {
        private readonly NodePin _in;

        public RerouteNode()
        {
            _in = AddInput("In", MaterialValueType.Float1);
            AddOutput("Out", MaterialValueType.Float1);
        }

        public override string Title => "Reroute";

        // パススルー: 上流の式をそのまま返す(中継点自体は式を持たない)。
        public override MaterialExpr Lower(IMaterialLowering lowering) => lowering.LowerInput(_in);
    }
}
