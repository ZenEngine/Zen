using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using Avalonia.Controls;
using Avalonia.Input;
using Avalonia.Layout;
using Avalonia.Media;
using Avalonia.Platform.Storage;
using ZenEditor.Controls;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.UndoRedo;
using ZenEditor.DetailPanel.ViewModels;
using ZenEditor.Reflection.Config;
using ZenEditor.UI;

namespace ZenEditor.App.AssetEditors
{
    /// <summary>
    /// TerrainAsset の編集タブ。上段 = 取り込みバー(Import Heightmap… / Import Material ID Map…)+ソース情報、
    /// 下段 = ConfigReflector スキーマ + NativeTarget の Details(層・高さスケール・原点)。
    /// ハイトマップは <see cref="TerrainSourceImport"/>(CLI と同じ実装)で取り込み、bulk 差し替えは
    /// INPC を発火しないため AssetManager.MarkDirty を明示する。TextureAssetEditor と同じコード構成。
    /// </summary>
    public static class TerrainAssetEditor
    {
        public static void Open(IUndoRedo? undo, string virtualPath, TerrainAsset terrain, IClipboardService? clipboard,
            IAssetManager assetManager, ZenEditor.DetailPanel.IPropertyEditorRegistry editors)
        {
            // ---- 取り込みバー ----
            var info = new TextBlock { VerticalAlignment = VerticalAlignment.Center, Margin = new Avalonia.Thickness(8, 0) };
            void RefreshInfo()
            {
                info.Text = terrain.HasHeightmap
                    ? $"{terrain.SourceFileName}  ({terrain.SourceFormat}{(terrain.SourceWidth > 0 ? $" {terrain.SourceWidth}×{terrain.SourceHeight}" : string.Empty)})"
                      + (terrain.MaterialIdFile != null ? $"   IDs: {terrain.MaterialIdFileName}" : string.Empty)
                    : "ハイトマップ未取り込み — Import Heightmap… で .exr / .png(16bit) / .r16 を指定";
            }
            RefreshInfo();

            ConfigSchema schema = ConfigReflector.BuildSchema(typeof(TerrainAsset));
            var vm = new DetailPanelViewModel(undo, schema.Registry, new SelectionService(), clipboard, editors: editors);
            vm.SetObject(schema.Root, new NativeTarget(terrain));

            var importHeight = new Button { Content = "Import Heightmap…", Padding = new Avalonia.Thickness(10, 4) };
            var importIds = new Button { Content = "Import Material ID Map…", Padding = new Avalonia.Thickness(10, 4) };
            importHeight.Click += async (_, _) =>
            {
                string? path = await PickFileAsync(importHeight, "Heightmap", TerrainSourceImport.HeightmapExtensions);
                if (path == null) return;
                string? error = TerrainSourceImport.ApplyHeightmapFile(terrain, path);
                if (error != null)
                {
                    info.Text = "Import failed: " + error;
                    return;
                }
                assetManager.MarkDirty(terrain.AssetId); // bulk 差し替えは INPC が飛ばない
                vm.SetObject(schema.Root, new NativeTarget(terrain)); // 寸法/ファイル名の表示を作り直す
                RefreshInfo();
            };
            importIds.Click += async (_, _) =>
            {
                string? path = await PickFileAsync(importIds, "Material ID Map (PNG)", TerrainSourceImport.MaterialIdExtensions);
                if (path == null) return;
                string? error = TerrainSourceImport.ApplyMaterialIdFile(terrain, path);
                if (error != null)
                {
                    info.Text = "Import failed: " + error;
                    return;
                }
                assetManager.MarkDirty(terrain.AssetId);
                vm.SetObject(schema.Root, new NativeTarget(terrain));
                RefreshInfo();
            };
            var bar = new StackPanel
            {
                Orientation = Orientation.Horizontal,
                Spacing = 6,
                Margin = new Avalonia.Thickness(8, 6),
                Children = { importHeight, importIds, info },
            };

            var details = new Border
            {
                BorderThickness = new Avalonia.Thickness(0, 1, 0, 0),
                BorderBrush = new SolidColorBrush(Color.FromRgb(64, 64, 64)),
                Child = new ZenEditor.DetailPanel.Views.DetailPanel { DataContext = vm },
            };

            // シェルフ: アセットエディタ共通(Save+Browse)。dirty は AssetManager の追跡に追従(印はタブ見出し)。
            var shelf = new AssetEditorShelf
            {
                TargetAsset = terrain.AssetId,
                IsDirty = assetManager.IsDirty(terrain.AssetId),
                SaveCommand = new CommunityToolkit.Mvvm.Input.RelayCommand(() =>
                {
                    if (terrain.AssetId.IsValid)
                    {
                        _ = assetManager.SaveAsync(terrain);
                    }
                }),
            };
            var document = new TabDocument($"Terrain — {Path.GetFileNameWithoutExtension(virtualPath)}")
            {
                IsDirty = shelf.IsDirty,
            };
            Action<AssetDirtyChanged> onDirtyChanged = change =>
            {
                if (change.Id == terrain.AssetId)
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
            DockPanel.SetDock(bar, Avalonia.Controls.Dock.Top);
            var root = new DockPanel { Children = { shelf, bar, details } };
            root.KeyDown += (_, e) =>
            {
                if (e.Key == Key.S && e.KeyModifiers == KeyModifiers.Control && terrain.AssetId.IsValid)
                {
                    _ = assetManager.SaveAsync(terrain);
                    e.Handled = true;
                }
            };

            EditorTab tab = EditorTabWindow.Open(root, document, terrain.AssetId.IsValid ? (object)terrain.AssetId : null);
            tab.Icon = ZenEditor.AssetTools.AssetTypeIcons.ResolveOptional(AssetTypeId.Of(typeof(TerrainAsset)));
            tab.Closed += () => assetManager.DirtyChanged -= onDirtyChanged;
        }

        private static async System.Threading.Tasks.Task<string?> PickFileAsync(Control anchor, string title, IReadOnlyList<string> extensions)
        {
            IStorageProvider? storage = TopLevel.GetTopLevel(anchor)?.StorageProvider;
            if (storage == null)
            {
                return null;
            }
            IReadOnlyList<IStorageFile> files = await storage.OpenFilePickerAsync(new FilePickerOpenOptions
            {
                Title = title,
                AllowMultiple = false,
                FileTypeFilter = new[] { new FilePickerFileType(title) { Patterns = extensions.Select(e => "*" + e).ToArray() } },
            });
            return files.Count > 0 ? files[0].TryGetLocalPath() : null;
        }

        /// <summary>メニュー無しの最小タブ契約(File 系は Ctrl+S / シェルフで足りる)。未保存印だけ追従させる。</summary>
        private sealed class TabDocument(string title) : IEditorTabDocument
        {
            public event System.ComponentModel.PropertyChangedEventHandler? PropertyChanged;

            public string TabTitle { get; } = title;

            private bool _isDirty;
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
        }
    }
}
