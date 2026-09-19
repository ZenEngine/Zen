using System;
using System.IO;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.UndoRedo;
using ZenEditor.UI;
using ZenEditor.AssetTools;

namespace ZenEditor.App.AssetEditors
{
    /// <summary>
    /// Texture2D 型(.znasset)をダブルクリックすると Texture2DAsset の編集ウィンドウを開く。
    /// 依存(アセットロード/Undo)は明示注入。サービスロケータ(IServiceProvider)は持たない。
    /// </summary>
    public sealed class TextureAssetEditorProvider : IAssetEditorProvider
    {
        private readonly IAssetManager _assets;
        private readonly IUndoRedo? _undo;
        private readonly IClipboardService? _clipboard;

        private readonly ZenEditor.DetailPanel.IPropertyEditorRegistry _editors;

        public TextureAssetEditorProvider(IAssetManager assets, IUndoRedo? undo, IClipboardService? clipboard,
            ZenEditor.DetailPanel.IPropertyEditorRegistry editors)
        {
            _editors = editors;
            _assets = assets;
            _undo = undo;
            _clipboard = clipboard;
        }

        public Type AssetType => typeof(Texture2DAsset);

        public async System.Threading.Tasks.Task OpenAsync(AssetEditorRequest request)
        {
            // AssetId からロード(レジストリで id→パス解決 → デシリアライズ)。AssetManager が単一の窓口。
            // 解決できなければ無効ハンドル → 既定値で開く。
            AssetHandle<Texture2DAsset> handle =
                await _assets.LoadAssetAsync<Texture2DAsset>(request.AssetId);
            Texture2DAsset texture = _assets.TryGet(handle, out Texture2DAsset loaded)
                ? loaded
                : new Texture2DAsset { Name = Path.GetFileNameWithoutExtension(request.VirtualPath) };

            TextureAssetEditor.Open(_undo, request.VirtualPath, texture, _clipboard, _assets, _editors);
        }
    }
}
