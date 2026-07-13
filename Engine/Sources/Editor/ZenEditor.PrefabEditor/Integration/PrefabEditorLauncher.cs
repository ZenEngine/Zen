using System.IO;
using Avalonia.Controls;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.DetailPanel;
using ZenEditor.PrefabEditor.ViewModels;
using ZenEditor.PrefabEditor.Views;
using ZenEditor.Reflection.Entities;

namespace ZenEditor.PrefabEditor.Integration
{
    /// <summary>Prefab Mode の窓を開く(ドキュメント型なので本体のドックは触らない)。</summary>
    public static class PrefabEditorLauncher
    {
        public static Window OpenAsset(
            Window? owner,
            string virtualPath,
            Prefab.PrefabAsset asset,
            EntityFactory entities,
            IAssetManager? assets = null,
            AssetReferencePropertyEditor? assetEditor = null)
        {
            string title = string.IsNullOrWhiteSpace(virtualPath)
                ? "Prefab - Zen"
                : $"Prefab - {Path.GetFileNameWithoutExtension(virtualPath)}";

            var window = new Window
            {
                Title = title,
                Width = 1100,
                Height = 720,
                WindowStartupLocation = owner != null
                    ? WindowStartupLocation.CenterOwner
                    : WindowStartupLocation.CenterScreen,
                Content = new PrefabEditorView
                {
                    AssetEditor = assetEditor,
                    // 窓ローカルの Undo(本体シーンの履歴と混ざらない)。
                    DataContext = new PrefabEditorViewModel(asset, entities, new UndoService(), assets),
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
