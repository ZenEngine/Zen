using System;
using System.Threading.Tasks;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Controls.ApplicationLifetimes;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.Extensibility;
using ZenEditor.Material;

using ZenEditor.DetailPanel;
namespace ZenEditor.MaterialEditor.Integration
{
    public sealed class MaterialAssetEditorProvider : IAssetEditorProvider
    {
        private readonly IAssetManager _assets;
        private readonly IUndoService? _undo;
        private readonly AssetReferencePropertyEditor? _assetEditor;
        private readonly UI.Services.IThumbnailService? _thumbnails;

        public MaterialAssetEditorProvider(IAssetManager assets, IUndoService? undo,
            AssetReferencePropertyEditor? assetEditor = null, UI.Services.IThumbnailService? thumbnails = null)
        {
            _assets = assets;
            _undo = undo;
            _assetEditor = assetEditor;
            _thumbnails = thumbnails;
        }

        public Type AssetType => typeof(MaterialAsset);

        public async Task OpenAsync(AssetEditorRequest request)
        {
            AssetHandle<MaterialAsset> handle =
                await _assets.LoadAssetAsync(new AssetId<MaterialAsset>(request.AssetId));
            MaterialAsset material = _assets.TryGet(handle, out MaterialAsset loaded)
                ? loaded
                : new MaterialAsset();

            Window? owner =
                (Application.Current?.ApplicationLifetime as IClassicDesktopStyleApplicationLifetime)?.MainWindow;
            MaterialEditorLauncher.OpenAsset(owner, request.VirtualPath, material, _undo, _assetEditor, _thumbnails);
        }
    }
}
