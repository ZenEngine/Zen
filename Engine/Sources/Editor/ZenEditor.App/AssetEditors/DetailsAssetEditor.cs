using System;
using System.IO;
using System.Threading.Tasks;
using Avalonia.Controls;
using Avalonia.Input;
using ZenEditor.AssetTools;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.DetailPanel.ViewModels;
using ZenEditor.Reflection.Config;
using ZenEditor.UI;
using ZenEditor.UndoRedo;

namespace ZenEditor.App.AssetEditors
{
    /// <summary>
    /// 資産のプロパティを詳細パネルだけで編集するタブ(データ資産の共通の編集画面)。ConfigReflector のスキーマ +
    /// NativeTarget の write-through。dirty は AssetManager の自動追跡。保存 = シェルフ / Ctrl+S。
    /// 保存 → 再 cook → 参照側の再結線は既存の鎖(RegisterAssetPath → NotifyAssetReloaded)に乗る。
    /// </summary>
    public static class DetailsAssetEditor
    {
        /// <param name="titlePrefix">タブ名の前置き(例 "Collection" → "Collection — 名前")。</param>
        public static void Open(Asset asset, string titlePrefix, string virtualPath, IUndoRedo? undo,
            IClipboardService? clipboard, IAssetManager assetManager, ZenEditor.DetailPanel.IPropertyEditorRegistry editors)
        {
            Type type = asset.GetType();
            ConfigSchema schema = ConfigReflector.BuildSchema(type);
            var vm = new DetailPanelViewModel(undo, schema.Registry, new SelectionService(), clipboard, editors: editors);
            vm.SetObject(schema.Root, new NativeTarget(asset));
            var details = new ZenEditor.DetailPanel.Views.DetailPanel { DataContext = vm };

            var shelf = new AssetEditorShelf
            {
                TargetAsset = asset.AssetId,
                IsDirty = assetManager.IsDirty(asset.AssetId),
                SaveCommand = new CommunityToolkit.Mvvm.Input.RelayCommand(() =>
                {
                    if (asset.AssetId.IsValid)
                    {
                        _ = assetManager.SaveAsync(asset);
                    }
                }),
            };
            var document = new TabDocument($"{titlePrefix} — {Path.GetFileNameWithoutExtension(virtualPath)}")
            {
                IsDirty = shelf.IsDirty,
            };
            Action<AssetDirtyChanged> onDirtyChanged = change =>
            {
                if (change.Id == asset.AssetId)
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
                if (e.Key == Key.S && e.KeyModifiers == KeyModifiers.Control && asset.AssetId.IsValid)
                {
                    _ = assetManager.SaveAsync(asset);
                    e.Handled = true;
                }
            };

            EditorTab tab = EditorTabWindow.Open(root, document, asset.AssetId.IsValid ? (object)asset.AssetId : null);
            tab.Icon = AssetTypeIcons.ResolveOptional(AssetTypeId.Of(type));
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

    /// <summary>
    /// <typeparamref name="TAsset"/> をダブルクリックしたら <see cref="DetailsAssetEditor"/> のタブを開く(データ資産の共通の開き口)。
    /// </summary>
    public sealed class DetailsAssetEditorProvider<TAsset> : IAssetEditorProvider where TAsset : Asset, new()
    {
        private readonly IAssetManager _assets;
        private readonly IUndoRedo? _undo;
        private readonly IClipboardService? _clipboard;
        private readonly ZenEditor.DetailPanel.IPropertyEditorRegistry _editors;
        private readonly string _titlePrefix;

        public DetailsAssetEditorProvider(string titlePrefix, IAssetManager assets, IUndoRedo? undo, IClipboardService? clipboard,
            ZenEditor.DetailPanel.IPropertyEditorRegistry editors)
        {
            _titlePrefix = titlePrefix;
            _assets = assets;
            _undo = undo;
            _clipboard = clipboard;
            _editors = editors;
        }

        public Type AssetType => typeof(TAsset);

        public async Task OpenAsync(AssetEditorRequest request)
        {
            AssetHandle<TAsset> handle = await _assets.LoadAssetAsync<TAsset>(request.AssetId);
            TAsset asset = _assets.TryGet(handle, out TAsset loaded) ? loaded : new TAsset();
            DetailsAssetEditor.Open(asset, _titlePrefix, request.VirtualPath, _undo, _clipboard, _assets, _editors);
        }
    }
}
