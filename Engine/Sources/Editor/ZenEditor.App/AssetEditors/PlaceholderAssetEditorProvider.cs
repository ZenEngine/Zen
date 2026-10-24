using System;
using System.IO;
using Avalonia.Controls;
using Avalonia.Layout;
using Avalonia.Media;
using ZenEditor.UI;
using ZenEditor.AssetTools;

namespace ZenEditor.App.AssetEditors
{
    /// <summary>
    /// 型別エディタが無い型のためのフォールバック(<see cref="IAssetEditorService.RegisterFallback"/> で登録)。
    /// 仮のエディタウィンドウを開く。型キー(<see cref="AssetType"/>)は使われない。
    /// </summary>
    internal sealed class PlaceholderAssetEditorProvider : IAssetEditorProvider
    {
        public Type AssetType => typeof(object); // フォールバック登録なので型キーは使われない

        public System.Threading.Tasks.Task OpenAsync(AssetEditorRequest request)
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
            return System.Threading.Tasks.Task.CompletedTask;
        }
    }
}
