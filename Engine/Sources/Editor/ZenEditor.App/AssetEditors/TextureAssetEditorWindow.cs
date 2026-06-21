using System.IO;
using Avalonia.Controls;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.DetailPanel.ViewModels;
using ZenEditor.Reflection.Config;

namespace ZenEditor.App.AssetEditors
{
    /// <summary>
    /// Texture2DAsset の編集ウィンドウ。SettingsWindow と同じ仕組みで、ConfigReflector のスキーマ +
    /// NativeTarget(write-through)を Details(PropertyGrid)に出す。コードのみ構成(XAML なし)。
    /// 当面はインメモリ編集(payload 未対応なので .znasset へは保存しない)。
    /// </summary>
    public sealed class TextureAssetEditorWindow : Window
    {
        public static void Show(Window? owner, IUndoService? undo, string virtualPath, Texture2DAsset texture)
        {
            var window = new TextureAssetEditorWindow(undo, virtualPath, texture);
            if (owner != null)
            {
                window.Show(owner);
            }
            else
            {
                window.Show();
            }
        }

        private TextureAssetEditorWindow(IUndoService? undo, string virtualPath, Texture2DAsset texture)
        {
            Title = $"Texture — {Path.GetFileNameWithoutExtension(virtualPath)}";
            Width = 380;
            Height = 480;
            WindowStartupLocation = WindowStartupLocation.CenterOwner;

            ConfigSchema schema = ConfigReflector.BuildSchema(typeof(Texture2DAsset));
            // 空の選択サービスでデモ表示を避け、インスタンスを直接 write-through 編集する。
            var vm = new DetailPanelViewModel(undo, schema.Registry, new SelectionService());
            vm.SetObject(schema.Root, new NativeTarget(texture));

            Content = new ZenEditor.DetailPanel.Views.DetailPanel { DataContext = vm };
        }
    }
}
