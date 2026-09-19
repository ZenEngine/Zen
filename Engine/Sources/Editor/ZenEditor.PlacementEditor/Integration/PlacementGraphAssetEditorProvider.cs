using System;
using System.IO;
using System.Threading.Tasks;
using ZenEditor.AssetTools;
using ZenEditor.Core.Assets;
using ZenEditor.Placement.Model;
using ZenEditor.PlacementEditor.ViewModels;
using ZenEditor.PlacementEditor.Views;
using ZenEditor.UI;
using ZenEditor.UndoRedo;

namespace ZenEditor.PlacementEditor.Integration
{
    /// <summary>Placement Graph 型(.znasset)をダブルクリックするとノードグラフエディタタブを開く。</summary>
    public sealed class PlacementGraphAssetEditorProvider : IAssetEditorProvider
    {
        private readonly IAssetManager _assets;
        private readonly IUndoRedo? _undo;

        public PlacementGraphAssetEditorProvider(IAssetManager assets, IUndoRedo? undo)
        {
            _assets = assets;
            _undo = undo;
        }

        public Type AssetType => typeof(PlacementGraphAsset);

        public async Task OpenAsync(AssetEditorRequest request)
        {
            AssetHandle<PlacementGraphAsset> handle = await _assets.LoadAssetAsync<PlacementGraphAsset>(request.AssetId);
            PlacementGraphAsset graph = _assets.TryGet(handle, out PlacementGraphAsset loaded) ? loaded : new PlacementGraphAsset();
            Open(request.VirtualPath, graph, _undo, _assets, request.AssetId);
        }

        public static EditorTab Open(string virtualPath, PlacementGraphAsset graph, IUndoRedo? undo, IAssetManager? assets, AssetId assetId = default)
        {
            string title = string.IsNullOrWhiteSpace(virtualPath) ? "Placement Graph" : Path.GetFileNameWithoutExtension(virtualPath);
            var vm = new PlacementGraphViewModel(graph, undo, assets) { TabTitle = title };
            var view = new PlacementGraphEditorView { DataContext = vm };
            return EditorTabWindow.Open(view, vm, assetId.IsValid ? (object)assetId : null);
        }
    }
}
