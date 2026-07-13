using System;
using System.Threading.Tasks;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Controls.ApplicationLifetimes;
using ZenEditor.Core.Assets;
using ZenEditor.DetailPanel;
using ZenEditor.Extensibility;
using ZenEditor.Reflection.Entities;

namespace ZenEditor.PrefabEditor.Integration
{
    /// <summary>コンテンツブラウザで Prefab(.znasset)を開いたときの振り分け先。</summary>
    public sealed class PrefabAssetEditorProvider : IAssetEditorProvider
    {
        private readonly IAssetManager _assets;
        private readonly EntityFactory _entities;
        private readonly AssetReferencePropertyEditor? _assetEditor;

        public PrefabAssetEditorProvider(
            IAssetManager assets, EntityFactory entities, AssetReferencePropertyEditor? assetEditor = null)
        {
            _assets = assets;
            _entities = entities;
            _assetEditor = assetEditor;
        }

        public Type AssetType => typeof(Prefab.PrefabAsset);

        public async Task OpenAsync(AssetEditorRequest request)
        {
            AssetHandle<Prefab.PrefabAsset> handle =
                await _assets.LoadAssetAsync(new AssetId<Prefab.PrefabAsset>(request.AssetId));
            if (!_assets.TryGet(handle, out Prefab.PrefabAsset prefab))
            {
                return; // id 未解決 / 型不一致
            }

            Window? owner =
                (Application.Current?.ApplicationLifetime as IClassicDesktopStyleApplicationLifetime)?.MainWindow;
            PrefabEditorLauncher.OpenAsset(owner, request.VirtualPath, prefab, _entities, _assets, _assetEditor);
        }
    }
}
