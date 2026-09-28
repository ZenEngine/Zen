using ZenEditor.UI;
using ZenEditor.AssetTools;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Modules;
using ZenEditor.Core.Services;
using ZenEditor.DetailPanel;
using ZenEditor.UndoRedo;

namespace ZenEditor.PlacementEditor.Integration
{
    /// <summary>Biome('BIOM')と Placement Graph('PLCG')のアセットエディタ provider を登録する。</summary>
    public sealed class PlacementEditorContribution : IModuleContribution
    {
        private readonly IAssetEditorService _editors;
        private readonly IAssetManager _assets;
        private readonly IUndoRedo _undo;
        private readonly IPropertyEditorRegistry _propertyEditors; // DetailPanelModule 登録の共有 1 個(野良 new 禁止)
        private readonly IClipboardService? _clipboard;

        public PlacementEditorContribution(IAssetEditorService editors, IAssetManager assets, IUndoRedo undo,
            IPropertyEditorRegistry propertyEditors, IClipboardService? clipboard = null)
        {
            _editors = editors;
            _assets = assets;
            _undo = undo;
            _propertyEditors = propertyEditors;
            _clipboard = clipboard;
        }

        public void Contribute()
        {
            _editors.RegisterProvider(new VegetationSetEditorProvider(_assets, _undo, _propertyEditors, _clipboard));
            _editors.RegisterProvider(new PlacementGraphAssetEditorProvider(_assets, _undo));
        }
    }
}
