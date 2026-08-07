using System.ComponentModel;
using Avalonia.Controls;
using Avalonia.Layout;
using Avalonia.Media;
using ZenEditor.Controls;

namespace ZenEditor.UI
{
    /// <summary>
    /// 読み取り専用のテキスト(JSON 等)を等幅で表示する簡易デバッグタブ。
    /// コードのみで構成(XAML なし)。コピー用ボタン付き。タブなのでドッキング/分離できる。
    /// </summary>
    public static class JsonViewer
    {
        public static void Show(string title, string text)
        {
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
            copyButton.Click += async (_, _) =>
            {
                if (TopLevel.GetTopLevel(box)?.Clipboard is { } clipboard)
                {
                    await clipboard.SetTextAsync(text);
                }
            };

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

            EditorTabWindow.Open(root, new TabDocument(title));
        }

        /// <summary>タブ契約(タイトルのみ。静的テキスト表示)。</summary>
        private sealed class TabDocument : IEditorTabDocument
        {
            public event PropertyChangedEventHandler? PropertyChanged
            {
                add { }
                remove { }
            }

            public TabDocument(string title) => TabTitle = title;

            public string TabTitle { get; }
        }
    }
}
