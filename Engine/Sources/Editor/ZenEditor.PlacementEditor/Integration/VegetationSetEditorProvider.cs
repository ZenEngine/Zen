using System;
using System.IO;
using System.Threading.Tasks;
using ZenEditor.AssetTools;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.DetailPanel;
using ZenEditor.Placement.Model;
using ZenEditor.PlacementEditor.ViewModels;
using ZenEditor.PlacementEditor.Views;
using ZenEditor.UI;
using ZenEditor.UndoRedo;

namespace ZenEditor.PlacementEditor.Integration
{
    /// <summary>植生セット(.znasset)をダブルクリックすると植生セットエディタタブ(バイオーム + レイヤー表 + 詳細)を開く。</summary>
    public sealed class VegetationSetEditorProvider : IAssetEditorProvider
    {
        private readonly IAssetManager _assets;
        private readonly IUndoRedo? _undo;
        private readonly IPropertyEditorRegistry _propertyEditors;
        private readonly IClipboardService? _clipboard;

        public VegetationSetEditorProvider(IAssetManager assets, IUndoRedo? undo, IPropertyEditorRegistry propertyEditors, IClipboardService? clipboard)
        {
            _assets = assets;
            _undo = undo;
            _propertyEditors = propertyEditors;
            _clipboard = clipboard;
        }

        public Type AssetType => typeof(VegetationSetAsset);

        public async Task OpenAsync(AssetEditorRequest request)
        {
            AssetHandle<VegetationSetAsset> handle = await _assets.LoadAssetAsync<VegetationSetAsset>(request.AssetId);
            VegetationSetAsset biome = _assets.TryGet(handle, out VegetationSetAsset loaded) ? loaded : new VegetationSetAsset();
            Open(request.VirtualPath, biome, _undo, _assets, _propertyEditors, _clipboard, request.AssetId);
        }

        /// <summary>タブを開く(ランチャ相当。テストやメニューからも呼べる)。</summary>
        public static EditorTab Open(string virtualPath, VegetationSetAsset biome, IUndoRedo? undo, IAssetManager? assets,
            IPropertyEditorRegistry editors, IClipboardService? clipboard, AssetId assetId = default)
        {
            string title = string.IsNullOrWhiteSpace(virtualPath) ? "Vegetation Set" : Path.GetFileNameWithoutExtension(virtualPath);
            var vm = new VegetationSetEditorViewModel(biome, undo, assets, editors, clipboard) { TabTitle = title };
            var view = new VegetationSetEditorView { DataContext = vm };
            EditorTab tab = EditorTabWindow.Open(view, vm, assetId.IsValid ? (object)assetId : null);
            tab.Icon = AssetTypeIcons.ResolveOptional(AssetTypeId.Of(typeof(VegetationSetAsset)));
            return tab;
        }
    }
}
