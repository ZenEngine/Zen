using System;
using Avalonia;
using ZenEditor.Material.Model.Nodes;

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
            // 詳細パネル/Undo 経由のモデル変更もヘッダ表示へ追従させる(VM とモデルは同寿命 = 購読解除不要)。
            model.PropertyChanged += (_, e) =>
            {
                if (e.PropertyName == nameof(CommentNode.Text))
                {
                    OnPropertyChanged(nameof(Text));
                }
            };
        }

        /// <summary>型付きモデル。XAML は <c>Comment.Width</c> 等でモデルへ直接 TwoWay 束縛する。</summary>
        public CommentNode Comment { get; }

        /// <summary>
        /// ヘッダのインライン編集の書き込み口(確定時だけ書かれる)。モデルへ書いてから
        /// <see cref="TextEdited"/>(編集前の文字列)を通知する = グラフ VM が Undo に積む。
        /// Undo/詳細パネルはモデルへ直接書くので、ここを通らない(二重記録しない)。
        /// </summary>
        public string Text
        {
            get => Comment.Text;
            set
            {
                string old = Comment.Text;
                if (old == value)
                {
                    return;
                }
                Comment.Text = value;
                TextEdited?.Invoke(this, old);
            }
        }

        /// <summary>インライン編集でヘッダ文字列が変わったとき(引数=この VM と編集前の文字列)。</summary>
        public Action<CommentNodeViewModel, string>? TextEdited { get; set; }

        /// <summary>
        /// コメント枠の自前リサイズ。グリップの向き(anchor=T/B/BR/BL)に応じて幅/高さ/位置を更新する。
        /// ドラッグ量(dx/dy)はエディタのズーム解除後=グラフ単位なのでそのまま加算できる。
        /// 処理したら true(未知の anchor は false=ビューはイベントを流す)。
        /// </summary>
        public bool ResizeFrom(string? anchor, double dx, double dy)
        {
            // サイズ/色などのデータはモデル(observable)が単一の真実。位置(Location)はグラフ構造で VM 側。
            CommentNode comment = Comment;
            const double minW = 80, minH = 50;
            switch (anchor)
            {
                case "T":
                    double newH = Math.Max(minH, comment.Height - dy);
                    double shiftY = comment.Height - newH; // 縮んだ分だけ上辺を移動
                    comment.Height = newH;
                    Location = new Point(Location.X, Location.Y + shiftY);
                    break;
                case "B":
                    comment.Height = Math.Max(minH, comment.Height + dy);
                    break;
                case "BR":
                    comment.Width = Math.Max(minW, comment.Width + dx);
                    comment.Height = Math.Max(minH, comment.Height + dy);
                    break;
                case "BL":
                    double newW = Math.Max(minW, comment.Width - dx);
                    double shift = comment.Width - newW; // 実際に縮んだ分だけ左辺を移動
                    comment.Width = newW;
                    Location = new Point(Location.X + shift, Location.Y);
                    comment.Height = Math.Max(minH, comment.Height + dy);
                    break;
                default:
                    return false;
            }
            return true;
        }
    }
}
