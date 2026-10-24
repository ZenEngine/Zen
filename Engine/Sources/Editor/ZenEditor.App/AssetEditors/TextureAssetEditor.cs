using System.IO;
using Avalonia.Controls;
using Avalonia.Input;
using Avalonia.Media;
using ZenEditor.Controls;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.UndoRedo;
using ZenEditor.DetailPanel.ViewModels;
using ZenEditor.UI;
using ZenEditor.Reflection.Config;

namespace ZenEditor.App.AssetEditors
{
    /// <summary>
    /// Texture2DAsset の編集タブ(<see cref="EditorTabWindow"/> に載る)。左に <see cref="TextureViewer"/>
    /// (ズーム/パン/チャンネル分離)、右に ConfigReflector のスキーマ + NativeTarget(write-through)の
    /// Details。コードのみ構成(XAML なし)。dirty は AssetManager が自動追跡(ObservableObject 観測)。
    /// ここは Ctrl+S 保存だけ担う。
    /// </summary>
    public static class TextureAssetEditor
    {
        public static void Open(IUndoRedo? undo, string virtualPath, Texture2DAsset texture, IClipboardService? clipboard,
            IAssetManager assetManager, ZenEditor.DetailPanel.IPropertyEditorRegistry editors)
        {
            TextureSourceData? source = texture.SourceData;
            string dimensions = source is { Width: > 0 } ? $" ({source.Width}×{source.Height})" : string.Empty;

            // 左: ピクセルビューア(ソースが無ければ空)。アセット設定への追従は StyledProperty への
            // Binding(Source = asset)で宣言する — 手動の PropertyChanged 購読/解除は持たない
            // (INPC 購読はバインディング側で weak = タブ破棄でリークしない)。
            var viewer = new TextureViewer();
            viewer.Bind(TextureViewer.HasMipsProperty,
                new Avalonia.Data.Binding(nameof(TextureAsset.MipGen))
                {
                    Source = texture,
                    Converter = new Avalonia.Data.Converters.FuncValueConverter<MipGenSettings, bool>(
                        m => m != MipGenSettings.NoMipmaps),
                });
            viewer.Bind(TextureViewer.AddressModeProperty,
                new Avalonia.Data.Binding(nameof(Texture2DAsset.AddressMode)) { Source = texture });
            viewer.Bind(TextureViewer.FlipGreenChannelProperty,
                new Avalonia.Data.Binding(nameof(Texture2DAsset.FlipGreenChannel)) { Source = texture });
            // 呼び手所有(AssetSystemV2_BulkApi.md L1): ピクセルはビューアが持ち、bulk 側のキャッシュは
            // ロード前の状態へ戻す(4K テクスチャがアセットに居座らない)。
            bool wasLoaded = source?.Pixels?.IsLoaded ?? false;
            byte[]? pixels = source?.Pixels?.Load();
            if (source?.Pixels != null && !wasLoaded)
            {
                source.Pixels.Unload();
            }
            // ビューアは RGBA8 で描く。ソースは元の深度/チャンネル数のまま入っているので畳んでから渡す
            // (16bit は上位バイト、float はクランプ + sRGB エンコード)。
            if (source != null && pixels != null
                && pixels.Length >= (long)source.Width * source.Height
                    * ZenEditor.Image.TextureSourceFormatInfo.BytesPerPixel(source.Format))
            {
                byte[] rgba = ZenEditor.Image.ImageConvert.ToRgba8(pixels, source.Width, source.Height, source.Format);
                viewer.Source = new ViewModels.TexturePixelSource(source.Width, source.Height, rgba);
            }

            // 右: プロパティ詳細。
            ConfigSchema schema = ConfigReflector.BuildSchema(typeof(Texture2DAsset));
            var vm = new DetailPanelViewModel(undo, schema.Registry, new SelectionService(), clipboard,
                editors: editors); // 共有編集子(省略 = 空レジストリに落ちる罠)
            vm.SetObject(schema.Root, new NativeTarget(texture));
            var details = new Border
            {
                BorderThickness = new Avalonia.Thickness(1, 0, 0, 0),
                BorderBrush = new SolidColorBrush(Color.FromRgb(64, 64, 64)),
                Child = new ZenEditor.DetailPanel.Views.DetailPanel { DataContext = vm },
            };

            // ビューポート(可変)| ドラッグ可能な仕切り | 詳細パネル(px・可変)。MeshPreviewEditorView と同じ構成。
            var grid = new Grid();
            grid.ColumnDefinitions.Add(new ColumnDefinition(1, GridUnitType.Star) { MinWidth = 320 });
            grid.ColumnDefinitions.Add(new ColumnDefinition(GridLength.Auto));
            grid.ColumnDefinitions.Add(new ColumnDefinition(340, GridUnitType.Pixel) { MinWidth = 240 });
            var splitter = new GridSplitter
            {
                Width = 5,
                Background = new SolidColorBrush(Color.FromRgb(0x0F, 0x11, 0x13)),
                ResizeDirection = GridResizeDirection.Columns,
                ResizeBehavior = GridResizeBehavior.PreviousAndNext,
            };
            Grid.SetColumn(viewer, 0);
            Grid.SetColumn(splitter, 1);
            Grid.SetColumn(details, 2);
            grid.Children.Add(viewer);
            grid.Children.Add(splitter);
            grid.Children.Add(details);

            // シェルフ: アセットエディタ共通(Save+Browse)。dirty は AssetManager の追跡に追従(印はタブ見出し)。
            var shelf = new AssetEditorShelf
            {
                TargetAsset = texture.AssetId,
                IsDirty = assetManager.IsDirty(texture.AssetId),
                SaveCommand = new CommunityToolkit.Mvvm.Input.RelayCommand(() =>
                {
                    if (texture.AssetId.IsValid)
                    {
                        _ = assetManager.SaveAsync(texture);
                    }
                }),
            };
            TabDocument document = null!; // 下で生成(dirty 追従クロージャから参照)
            System.Action<AssetDirtyChanged> onDirtyChanged = change =>
            {
                if (change.Id == texture.AssetId)
                {
                    Avalonia.Threading.Dispatcher.UIThread.Post(() =>
                    {
                        shelf.IsDirty = change.IsDirty;
                        document.IsDirty = change.IsDirty;
                    });
                }
            };
            assetManager.DirtyChanged += onDirtyChanged;

            DockPanel.SetDock(shelf, Avalonia.Controls.Dock.Top);
            var root = new DockPanel { Children = { shelf, grid } };

            // dirty は AssetManager が自動で追跡する(ロード時に PropertyChanged を購読)。ここは Ctrl+S 保存のみ。
            // 保存後 AssetManager が dirty を解除 → コンテンツブラウザの未保存バッジも消える。
            grid.KeyDown += (_, e) =>
            {
                if (e.Key == Key.S && e.KeyModifiers == KeyModifiers.Control && texture.AssetId.IsValid)
                {
                    _ = assetManager.SaveAsync(texture);
                    e.Handled = true;
                }
            };

            // タブ化契約(IEditorTabDocument)経由で開く。メニュー追従・Close 結線・後始末は汎用側が配線する。
            document = new TabDocument(
                $"Texture — {Path.GetFileNameWithoutExtension(virtualPath)}{dimensions}",
                texture, assetManager) { IsDirty = shelf.IsDirty };
            EditorTab tab = EditorTabWindow.Open(
                root, document, texture.AssetId.IsValid ? (object)texture.AssetId : null);
            tab.Closed += () => assetManager.DirtyChanged -= onDirtyChanged;
        }

        /// <summary>
        /// タブ契約の実装(このエディタは VM を持たないコード構成なので専用の小さなドキュメント)。
        /// メニューバー(File: 保存/閉じる)を中央レジストリから組み、登録変化で作り直す。
        /// </summary>
        private sealed class TabDocument : IEditorTabDocument
        {
            private readonly Texture2DAsset _texture;
            private readonly IAssetManager _assets;
            private readonly System.Action _rebuildMenu;
            private System.Collections.Generic.IReadOnlyList<Avalonia.Controls.Control>? _menuItems;
            private System.Action? _close;

            public event System.ComponentModel.PropertyChangedEventHandler? PropertyChanged;

            public TabDocument(string title, Texture2DAsset texture, IAssetManager assets)
            {
                TabTitle = title;
                _texture = texture;
                _assets = assets;
                _rebuildMenu = () => Avalonia.Threading.Dispatcher.UIThread.Post(BuildMenu);
                if (EditorUI.Menus is { } menus)
                {
                    menus.Changed += _rebuildMenu;
                }
                BuildMenu();
            }

            public string TabTitle { get; }

            private bool _isDirty;
            /// <summary>未保存印(タブ見出しの *)。AssetManager の dirty 追跡に追従させる。</summary>
            public bool IsDirty
            {
                get => _isDirty;
                set
                {
                    if (_isDirty == value)
                    {
                        return;
                    }
                    _isDirty = value;
                    PropertyChanged?.Invoke(this, new System.ComponentModel.PropertyChangedEventArgs(nameof(IsDirty)));
                }
            }

            public System.Collections.IEnumerable? TabMenuItems => _menuItems;

            public System.Action? CloseTab
            {
                set
                {
                    _close = value;
                    BuildMenu(); // 閉じる可否が変わるので作り直す
                }
            }

            public void OnTabClosed()
            {
                if (EditorUI.Menus is { } menus)
                {
                    menus.Changed -= _rebuildMenu;
                }
            }

            private void BuildMenu()
            {
                _menuItems = TabMenuBar.Build(
                    Plugins.Contributions.TextureEditorMenuContribution.MenuId,
                    new Plugins.Contributions.TextureEditorCommandContext(
                        _texture, _assets, () => _close?.Invoke()));
                PropertyChanged?.Invoke(this,
                    new System.ComponentModel.PropertyChangedEventArgs(nameof(TabMenuItems)));
            }
        }
    }
}
