using ZenEditor.App.AssetEditors;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.Extensibility;
using ZenEditor.MaterialEditor.Integration;

namespace ZenEditor.App.Plugins.Contributions
{
    /// <summary>アセット型ごとのエディタ振り分け(型別プロバイダ + フォールバック仮窓)を登録する。</summary>
    internal sealed class AssetEditorsContribution : IEditorContribution
    {
        private readonly IAssetEditorService _editors;
        private readonly AssetManager _assets;
        private readonly IUndoService _undo;
        private readonly ISceneService _scene;
        private readonly IClipboardService _clipboard;

        public AssetEditorsContribution(IAssetEditorService editors, AssetManager assets, IUndoService undo, ISceneService scene, IClipboardService clipboard)
        {
            _editors = editors;
            _assets = assets;
            _undo = undo;
            _scene = scene;
            _clipboard = clipboard;
        }

        public void Contribute()
        {
            // 型別エディタが無い型はフォールバック(仮窓)。
            _editors.RegisterFallback(new PlaceholderAssetEditorProvider());
            // "Material" 型はマテリアルエディタで開く。
            _editors.RegisterProvider(new MaterialAssetEditorProvider());
            // "Texture2D" 型は Texture2DAsset の編集ウィンドウで開く(依存は明示注入)。
            _editors.RegisterProvider(new TextureAssetEditorProvider(_assets, _undo, _clipboard));
            // "World" 型はダブルクリックで編集ウィンドウでなくシーンを開く。
            _editors.RegisterProvider(new WorldSceneEditorProvider(_scene));
        }
    }
}
