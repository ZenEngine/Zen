using ZenEditor.MaterialEditor.Model.Nodes;

namespace ZenEditor.MaterialEditor.ViewModels
{
    /// <summary>
    /// コメント枠の VM。GroupingNode で描画する。データ(Text/Width/Height/Color)はモデルが単一の真実で、
    /// ビューは <see cref="Comment"/> 経由でモデル(observable)へ直接束縛する。VM はグラフ構造(Location 等)担当。
    /// </summary>
    public sealed class CommentNodeViewModel : MaterialNodeViewModel
    {
        public CommentNodeViewModel(CommentNode model) : base(model)
        {
            Comment = model;
        }

        /// <summary>型付きモデル。XAML は <c>Comment.Text</c> 等でモデルへ直接 TwoWay 束縛する。</summary>
        public CommentNode Comment { get; }
    }
}
