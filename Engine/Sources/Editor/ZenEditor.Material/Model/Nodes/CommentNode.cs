using System.ComponentModel;
using ZenEditor.Core.Serialization;
using CommunityToolkit.Mvvm.ComponentModel;
using ZenEditor.Material.Compiler;
using ZenEditor.Mathematics;

namespace ZenEditor.Material.Model.Nodes
{
    /// <summary>
    /// コメント(グルーピング枠)。ピンを持たず、コンパイル対象外。UE のコメント枠相当で、
    /// 矩形内のノードを視覚的に内包し、枠を動かすと中のノードも一緒に動く(GroupingNode の挙動)。
    /// データプロパティは observable。詳細パネルとキャンバス(インライン編集/グリップ)が同一モデルを観測する。
    /// </summary>
    [ZnClass]
    public sealed partial class CommentNode : MaterialNode
    {
        public CommentNode()
        {
            // 既定値(常駐 CDO は持たず、生成時に初期化)。
            Text = "Comment";
            Width = 220;
            Height = 160;
            CommentColor = new LinearColor(0.043f, 0.054f, 0.067f, 0.65f);
        }

        public override string Title => Text;

        [ObservableProperty]
        [NotifyPropertyChangedFor(nameof(Title))]
        [DisplayName("Text")]
        [Category("Comment")]
        [ZnProperty]
        public partial string Text { get; set; }

        [ObservableProperty]
        [DisplayName("Width")]
        [Category("Comment")]
        [ZnProperty]
        public partial double Width { get; set; }

        [ObservableProperty]
        [DisplayName("Height")]
        [Category("Comment")]
        [ZnProperty]
        public partial double Height { get; set; }

        /// <summary>枠(ヘッダ)の色。DetailPanel の ColorPicker で変更できる。</summary>
        [ObservableProperty]
        [DisplayName("Comment Color")]
        [Category("Comment")]
        [ZnProperty]
        public partial LinearColor CommentColor { get; set; }

        // ピンが無く接続されないのでコンパイラから lower されることはない(防御的に定数を返す)。
        public override MaterialExpr Lower(IMaterialLowering lowering) =>
            new ConstantExpr(0f) { Source = this };
    }
}
