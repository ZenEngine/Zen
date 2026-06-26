using System.IO;
using Avalonia.Controls;
using Avalonia.Media;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.DetailPanel.ViewModels;
using ZenEditor.Extensibility;
using ZenEditor.Reflection.Config;

namespace ZenEditor.App.AssetEditors
{
    /// <summary>
    /// Texture2DAsset の編集ウィンドウ。左に <see cref="TextureViewer"/>(ズーム/パン/チャンネル分離)、
    /// 右に ConfigReflector のスキーマ + NativeTarget(write-through)の Details。コードのみ構成(XAML なし)。
    /// 編集はインメモリ(保存は未対応)。
    /// </summary>
    public sealed class TextureAssetEditorWindow : Window
    {
        public static void Show(Window? owner, IUndoService? undo, string virtualPath, Texture2DAsset texture, IClipboardService? clipboard)
        {
            var window = new TextureAssetEditorWindow(undo, virtualPath, texture, clipboard);
            if (owner != null)
            {
                window.Show(owner);
            }
            else
            {
                window.Show();
            }
        }

        private TextureAssetEditorWindow(IUndoService? undo, string virtualPath, Texture2DAsset texture, IClipboardService? clipboard)
        {
            TextureSourceData? source = texture.SourceData;
            string dimensions = source is { Width: > 0 } ? $" ({source.Width}×{source.Height})" : string.Empty;
            Title = $"Texture — {Path.GetFileNameWithoutExtension(virtualPath)}{dimensions}";
            Width = 920;
            Height = 560;
            WindowStartupLocation = WindowStartupLocation.CenterOwner;

            // 左: ピクセルビューア(ソースが無ければ空)。
            var viewer = new TextureViewer();
            byte[]? pixels = source?.Pixels?.Load();
            if (source != null && pixels != null && pixels.Length >= source.Width * source.Height * 4)
            {
                viewer.SetImage(source.Width, source.Height, pixels);
            }

            // 右: プロパティ詳細。
            ConfigSchema schema = ConfigReflector.BuildSchema(typeof(Texture2DAsset));
            var vm = new DetailPanelViewModel(undo, schema.Registry, new SelectionService(), clipboard);
            vm.SetObject(schema.Root, new NativeTarget(texture));
            var details = new Border
            {
                BorderThickness = new Avalonia.Thickness(1, 0, 0, 0),
                BorderBrush = new SolidColorBrush(Color.FromRgb(64, 64, 64)),
                Child = new ZenEditor.DetailPanel.Views.DetailPanel { DataContext = vm },
            };

            var grid = new Grid { ColumnDefinitions = new ColumnDefinitions("*,340") };
            Grid.SetColumn(viewer, 0);
            Grid.SetColumn(details, 1);
            grid.Children.Add(viewer);
            grid.Children.Add(details);
            Content = grid;
        }
    }
}
