using System.Threading.Tasks;
using Avalonia.Controls;
using Avalonia.Layout;
using Avalonia.Media;

namespace ZenEditor.App.Views
{
    /// <summary>
    /// 読み取り専用のテキスト(JSON 等)を等幅で表示する簡易デバッグウィンドウ。
    /// コードのみで構成(XAML なし)。コピー用ボタン付き。
    /// </summary>
    public sealed class JsonViewerWindow : Window
    {
        private readonly string _text;

        public static void Show(Window? owner, string title, string text)
        {
            var window = new JsonViewerWindow(title, text);
            if (owner != null)
            {
                window.Show(owner);
            }
            else
            {
                window.Show();
            }
        }

        private JsonViewerWindow(string title, string text)
        {
            _text = text;
            Title = title;
            Width = 640;
            Height = 520;
            WindowStartupLocation = WindowStartupLocation.CenterOwner;

            var box = new TextBox
            {
                Text = text,
                IsReadOnly = true,
                AcceptsReturn = true,
                TextWrapping = TextWrapping.NoWrap,
                FontFamily = new FontFamily("Cascadia Code, Consolas, Courier New, monospace"),
            };
            ScrollViewer.SetHorizontalScrollBarVisibility(box, Avalonia.Controls.Primitives.ScrollBarVisibility.Auto);
            ScrollViewer.SetVerticalScrollBarVisibility(box, Avalonia.Controls.Primitives.ScrollBarVisibility.Auto);

            var copyButton = new Button { Content = "Copy", Margin = new Avalonia.Thickness(8) };
            copyButton.Click += async (_, _) => await CopyAsync();

            var bottomBar = new StackPanel
            {
                Orientation = Orientation.Horizontal,
                HorizontalAlignment = HorizontalAlignment.Right,
            };
            bottomBar.Children.Add(copyButton);
            DockPanel.SetDock(bottomBar, Avalonia.Controls.Dock.Bottom);

            var root = new DockPanel();
            root.Children.Add(bottomBar);
            root.Children.Add(box);
            Content = root;
        }

        private async Task CopyAsync()
        {
            if (Clipboard is { } clipboard)
            {
                await clipboard.SetTextAsync(_text);
            }
        }
    }
}
