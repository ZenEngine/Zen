using System.IO;
using Avalonia.Controls;
using ZenEditor.Core.Assets;
using ZenEditor.Reflection;
using ZenEditor.UiLayoutEditor.ViewModels;
using ZenEditor.UiLayoutEditor.Views;

namespace ZenEditor.UiLayoutEditor.Integration
{
    /// <summary>UI レイアウトエディタの窓を開く(ドキュメント型なので本体のドックは触らない)。</summary>
    public static class UiLayoutEditorLauncher
    {
        public static Window OpenAsset(
            Window? owner,
            string virtualPath,
            UiLayoutAsset asset,
            TypeRegistry registry,
            IAssetManager? assets = null)
        {
            string title = string.IsNullOrWhiteSpace(virtualPath)
                ? "UI Layout Editor - Zen"
                : $"UI Layout Editor - {Path.GetFileNameWithoutExtension(virtualPath)}";

            var window = new Window
            {
                Title = title,
                Width = 1100,
                Height = 720,
                WindowStartupLocation = owner != null
                    ? WindowStartupLocation.CenterOwner
                    : WindowStartupLocation.CenterScreen,
                Content = new UiLayoutEditorView
                {
                    DataContext = new UiLayoutEditorViewModel(asset, registry, assets),
                },
            };

            if (owner != null)
            {
                window.Show(owner);
            }
            else
            {
                window.Show();
            }
            return window;
        }
    }
}
