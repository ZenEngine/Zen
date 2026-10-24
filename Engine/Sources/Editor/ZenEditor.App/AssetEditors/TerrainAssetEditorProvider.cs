using System;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.UndoRedo;
using ZenEditor.AssetTools;
using ZenEditor.UI;

namespace ZenEditor.App.AssetEditors
{
    /// <summary>Terrain 型(.znasset)をダブルクリックすると TerrainAsset の編集タブ(取り込みバー + Details)を開く。</summary>
    public sealed class TerrainAssetEditorProvider : IAssetEditorProvider
    {
        private readonly IAssetManager _assets;
        private readonly IUndoRedo? _undo;
        private readonly IClipboardService? _clipboard;
        private readonly ZenEditor.DetailPanel.IPropertyEditorRegistry _editors;

        public TerrainAssetEditorProvider(IAssetManager assets, IUndoRedo? undo, IClipboardService? clipboard,
            ZenEditor.DetailPanel.IPropertyEditorRegistry editors)
        {
            _assets = assets;
            _undo = undo;
            _clipboard = clipboard;
            _editors = editors;
        }

        public Type AssetType => typeof(TerrainAsset);

        public async System.Threading.Tasks.Task OpenAsync(AssetEditorRequest request)
        {
            AssetHandle<TerrainAsset> handle = await _assets.LoadAssetAsync<TerrainAsset>(request.AssetId);
            TerrainAsset terrain = _assets.TryGet(handle, out TerrainAsset loaded) ? loaded : new TerrainAsset();
            TerrainAssetEditor.Open(_undo, request.VirtualPath, terrain, _clipboard, _assets, _editors);
        }
    }
}
