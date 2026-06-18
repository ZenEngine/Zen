using System.IO;
using Avalonia.Controls;
using Avalonia.Layout;
using Avalonia.Media;
using ZenEditor.Extensibility;

namespace ZenEditor.App.AssetEditors
{
    /// <summary>
    /// 既定のフォールバック・アセットエディタ。型別の専用エディタが未登録のアセットに対し、
    /// 仮のエディタウィンドウを開く。将来、型ごとの <see cref="IAssetEditorProvider"/> を
    /// 後から登録すれば(後勝ちで)こちらを上書きできる。
    /// </summary>
    internal sealed class PlaceholderAssetEditorProvider : IAssetEditorProvider
    {
        public bool CanHandle(AssetEditorRequest request) => true;

        public void Open(AssetEditorRequest request)
        {
            string name = Path.GetFileName(request.VirtualPath);

            var window = new Window
            {
                Title = $"Asset Editor — {name}",
                Width = 480,
                Height = 300,
                WindowStartupLocation = WindowStartupLocation.CenterScreen,
                Content = new StackPanel
                {
                    Margin = new Avalonia.Thickness(16),
                    Spacing = 8,
                    Children =
                    {
                        new TextBlock { Text = name, FontSize = 16, FontWeight = FontWeight.SemiBold },
                        new TextBlock { Text = request.VirtualPath, Opacity = 0.7, TextWrapping = TextWrapping.Wrap },
                        new TextBlock
                        {
                            Text = string.IsNullOrEmpty(request.Extension)
                                ? "(no specific editor registered)"
                                : $"No editor registered for '{request.Extension}' yet.",
                            Opacity = 0.5,
                            Margin = new Avalonia.Thickness(0, 8, 0, 0),
                        },
                    },
                },
            };

            window.Show();
        }
    }
}
