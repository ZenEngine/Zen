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
        private readonly AssetReferencePropertyEditor _assetEditor; // 必須(DI singleton。野良 new 禁止)
        private readonly UI.Services.IThumbnailService? _thumbnails;
        private readonly ZenEditor.RuntimePreview.AssetPreviewService? _preview; // プレビュー基盤(未登録=枠は空)
        private readonly ILogService? _log; // 埋め込みが外れた理由の可視化(無言スキップ防止)

        public MaterialAssetEditorProvider(IAssetManager assets, IUndoService? undo,
            AssetReferencePropertyEditor assetEditor, UI.Services.IThumbnailService? thumbnails = null,
            ZenEditor.RuntimePreview.AssetPreviewService? preview = null, ILogService? log = null)
        {
            _assets = assets;
            _undo = undo;
            _assetEditor = assetEditor;
            _thumbnails = thumbnails;
            _preview = preview;
            _log = log;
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
            MaterialEditorLauncher.OpenAsset(owner, request.VirtualPath, material, _undo, _assetEditor, _thumbnails,
                request.AssetId, _preview, _log, _assets);
        }
    }
}
