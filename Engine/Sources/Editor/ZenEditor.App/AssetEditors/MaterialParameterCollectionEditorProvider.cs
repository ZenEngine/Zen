using System;
using System.IO;
using Avalonia.Controls;
using Avalonia.Input;
using ZenEditor.AssetTools;
using ZenEditor.Controls;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.DetailPanel.ViewModels;
using ZenEditor.Material;
using ZenEditor.Reflection.Config;
using ZenEditor.UI;
using ZenEditor.UndoRedo;

namespace ZenEditor.App.AssetEditors
{
    /// <summary>
    /// Material Parameter Collection 型(.znasset)をダブルクリックすると、スカラ/ベクトルパラメータの表を Details で編集する
    /// タブを開く(Docs/Design/MaterialParameterCollection.md)。TerrainAssetEditor と同じコード構成(ConfigReflector スキーマ +
    /// NativeTarget の write-through。dirty は AssetManager の自動追跡。保存 = シェルフ / Ctrl+S)。
    /// 保存 → 再 cook → 参照するマテリアルの再結線は既存の鎖(RegisterAssetPath → NotifyAssetReloaded)に乗る。
    /// </summary>
    public sealed class MaterialParameterCollectionEditorProvider : IAssetEditorProvider
    {
        private readonly IAssetManager _assets;
        private readonly IUndoRedo? _undo;
        private readonly IClipboardService? _clipboard;
        private readonly ZenEditor.DetailPanel.IPropertyEditorRegistry _editors;

        public MaterialParameterCollectionEditorProvider(IAssetManager assets, IUndoRedo? undo, IClipboardService? clipboard,
            ZenEditor.DetailPanel.IPropertyEditorRegistry editors)
        {
            _assets = assets;
            _undo = undo;
            _clipboard = clipboard;
            _editors = editors;
        }

        public Type AssetType => typeof(MaterialParameterCollectionAsset);

        public async System.Threading.Tasks.Task OpenAsync(AssetEditorRequest request)
        {
            AssetHandle<MaterialParameterCollectionAsset> handle =
                await _assets.LoadAssetAsync<MaterialParameterCollectionAsset>(request.AssetId);
            MaterialParameterCollectionAsset collection = _assets.TryGet(handle, out MaterialParameterCollectionAsset loaded)
                ? loaded
                : new MaterialParameterCollectionAsset();
            Open(_undo, request.VirtualPath, collection, _clipboard, _assets, _editors);
        }

        public static void Open(IUndoRedo? undo, string virtualPath, MaterialParameterCollectionAsset collection,
            IClipboardService? clipboard, IAssetManager assetManager, ZenEditor.DetailPanel.IPropertyEditorRegistry editors)
        {
            ConfigSchema schema = ConfigReflector.BuildSchema(typeof(MaterialParameterCollectionAsset));
            var vm = new DetailPanelViewModel(undo, schema.Registry, new SelectionService(), clipboard, editors: editors);
            vm.SetObject(schema.Root, new NativeTarget(collection));
            var details = new ZenEditor.DetailPanel.Views.DetailPanel { DataContext = vm };

            var shelf = new AssetEditorShelf
            {
                TargetAsset = collection.AssetId,
                IsDirty = assetManager.IsDirty(collection.AssetId),
                SaveCommand = new CommunityToolkit.Mvvm.Input.RelayCommand(() =>
                {
                    if (collection.AssetId.IsValid)
                    {
                        _ = assetManager.SaveAsync(collection);
                    }
                }),
            };
            var document = new TabDocument($"Collection — {Path.GetFileNameWithoutExtension(virtualPath)}")
            {
                IsDirty = shelf.IsDirty,
            };
            Action<AssetDirtyChanged> onDirtyChanged = change =>
            {
                if (change.Id == collection.AssetId)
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
            var root = new DockPanel { Children = { shelf, details } };
            root.KeyDown += (_, e) =>
            {
                if (e.Key == Key.S && e.KeyModifiers == KeyModifiers.Control && collection.AssetId.IsValid)
                {
                    _ = assetManager.SaveAsync(collection);
                    e.Handled = true;
                }
            };

            EditorTab tab = EditorTabWindow.Open(root, document, collection.AssetId.IsValid ? (object)collection.AssetId : null);
            tab.Icon = AssetTypeIcons.ResolveOptional(AssetTypeId.Of(typeof(MaterialParameterCollectionAsset)));
            tab.Closed += () => assetManager.DirtyChanged -= onDirtyChanged;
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
