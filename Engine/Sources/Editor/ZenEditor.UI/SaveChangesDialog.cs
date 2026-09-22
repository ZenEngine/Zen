using System.Threading.Tasks;
using Avalonia.Controls;
using Avalonia.Media;
using ZenEditor.Controls;

namespace ZenEditor.UI
{
    /// <summary>
    /// 未保存の変更がある状態で閉じようとしたときの 3 択。
    /// <b><see cref="Cancel"/> を 0 にしてある</b>: <c>ShowDialog&lt;T&gt;</c> は結果を設定せずに閉じられた
    /// (× ボタン / Esc)ときに default(T) を返すので、既定が「取り消し」= 変更が消えない側になる。
    /// </summary>
    public enum SaveChangesChoice
    {
        Cancel = 0,
        Save,
        Discard,
    }

    /// <summary>
    /// 未保存確認のモーダル(コードのみ)。枠・余白・ボタン配置は <see cref="ZenDialogWindow"/>(エディタ共通)。
    /// </summary>
    public sealed class SaveChangesDialog : ZenDialogWindow
    {
        public static Task<SaveChangesChoice> ShowAsync(Window? owner, string title, string message, string details)
        {
            if (owner == null)
            {
                return Task.FromResult(SaveChangesChoice.Cancel);
            }
            return new SaveChangesDialog(title, message, details).ShowDialog<SaveChangesChoice>(owner);
        }

        private SaveChangesDialog(string title, string message, string details)
        {
            Title = title;
            Width = 520;
            SizeToContent = SizeToContent.Height;

            var body = new StackPanel
            {
                Spacing = 12,
                Children = { new TextBlock { Text = message, TextWrapping = TextWrapping.Wrap } },
            };
            if (!string.IsNullOrEmpty(details))
            {
                // 対象の一覧。多いときは呼び出し側が件数へ畳んでいる(UnsavedChanges.Describe)。
                body.Children.Add(new ScrollViewer
                {
                    MaxHeight = 180,
                    Content = new TextBlock { Text = details, TextWrapping = TextWrapping.Wrap, Opacity = 0.85 },
                });
            }
            SetBody(body);

            AddButton("保存して続行", ZenDialogButtonKind.Primary, () => Close(SaveChangesChoice.Save));
            AddButton("保存しない", ZenDialogButtonKind.Secondary, () => Close(SaveChangesChoice.Discard));
            Button cancel = AddButton("キャンセル", ZenDialogButtonKind.Cancel, () => Close(SaveChangesChoice.Cancel));

            // 既定の focus は取り消し側(Enter は「保存して続行」= Primary に結線済み)。
            Opened += (_, _) => cancel.Focus();
        }
    }
}
