using System.Threading.Tasks;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Layout;
using Avalonia.Media;

namespace ZenEditor.UI
{
    /// <summary>
    /// 汎用の確認モーダル(コードのみ・XAML なし)。<b>既定 = キャンセル</b>(Enter/Esc ともキャンセル側。
    /// 破壊的操作の誤爆防止)。OK でだけ true を返す。owner が無い(ヘッドレス等)ときはダイアログを
    /// 出せないので false(= 実行しない)を返す。
    /// </summary>
    public sealed class ConfirmDialog : Window
    {
        public static Task<bool> ShowAsync(
            Window? owner, string title, string message, string okLabel = "OK", string cancelLabel = "Cancel")
        {
            if (owner == null)
            {
                return Task.FromResult(false);
            }
            return new ConfirmDialog(title, message, okLabel, cancelLabel).ShowDialog<bool>(owner);
        }

        private ConfirmDialog(string title, string message, string okLabel, string cancelLabel)
        {
            Title = title;
            Width = 480;
            SizeToContent = SizeToContent.Height;
            CanResize = false;
            WindowStartupLocation = WindowStartupLocation.CenterOwner;

            var ok = new Button { Content = okLabel, MinWidth = 90 };
            ok.Click += (_, _) => Close(true);

            // 既定 = キャンセル(IsDefault で Enter、IsCancel で Esc/閉じるボタン)。
            var cancel = new Button { Content = cancelLabel, IsDefault = true, IsCancel = true, MinWidth = 90 };
            cancel.Click += (_, _) => Close(false);

            Content = new StackPanel
            {
                Margin = new Thickness(16),
                Spacing = 12,
                Children =
                {
                    new TextBlock { Text = message, TextWrapping = TextWrapping.Wrap },
                    new StackPanel
                    {
                        Orientation = Orientation.Horizontal,
                        HorizontalAlignment = HorizontalAlignment.Right,
                        Spacing = 8,
                        Children = { ok, cancel },
                    },
                },
            };

            Opened += (_, _) => cancel.Focus();
        }
    }
}
