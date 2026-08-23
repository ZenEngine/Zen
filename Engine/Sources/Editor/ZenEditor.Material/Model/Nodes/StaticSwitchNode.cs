using System.ComponentModel;
using ZenEditor.Core.Serialization;
using ZenEditor.Material.Compiler;

namespace ZenEditor.Material.Model.Nodes
{
    /// <summary>
    /// コンパイル時分岐。<see cref="Value"/> で選ばれた側の入力だけを lower し、もう一方は
    /// **式ごと生成ソースから消える**(そこにだけ繋がるパラメータ/テクスチャはブロックにも載らない)。
    /// 値はソースへ焼かれるため、切り替えると SourceHash が変わり別 PSO になる —
    /// 「パラメータ値は permutation を増やさない」不変条件の**明示的な例外**(動的分岐と違い
    /// 不使用側のコスト・レジスタ圧を完全にゼロにするのが目的。乱用すると PSO が組合せ爆発する)。
    /// </summary>
    [ZnClass]
    public sealed class StaticSwitchNode : MaterialNode
    {
        private readonly NodePin _true, _false;
        private bool _value = true;

        public StaticSwitchNode()
        {
            _true = AddInput("True", MaterialValueType.Float1, defaultValue: 1.0f);
            _false = AddInput("False", MaterialValueType.Float1, defaultValue: 0.0f);
            AddOutput("Out", MaterialValueType.Float1);
        }

        public override string Title => "Static Switch";

        /// <summary>true = True 側 / false = False 側を採用(コンパイル時に確定)。</summary>
        [ZnProperty]
        [DisplayName("Value")]
        public bool Value
        {
            get => _value;
            set => SetProperty(ref _value, value);
        }

        /// <summary>取られない側はグレーアウト(接続は保持 = 切り替えれば配線が復活する)。</summary>
        public override bool IsInputUsable(NodePin pin) => pin == (Value ? _true : _false);

        public override MaterialExpr Lower(IMaterialLowering l) =>
            l.LowerInput(Value ? _true : _false); // 不採用側は lower すらしない(式・パラメータごと消える)
    }
}
