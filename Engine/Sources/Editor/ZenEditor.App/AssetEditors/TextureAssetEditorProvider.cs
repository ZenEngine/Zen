using System;
using System.IO;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Controls.ApplicationLifetimes;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.Extensibility;

namespace ZenEditor.App.AssetEditors
{
    /// <summary>
    /// Texture2D 型(.znasset)をダブルクリックすると Texture2DAsset の編集ウィンドウを開く。
    /// 依存(アセットロード/Undo)は明示注入。サービスロケータ(IServiceProvider)は持たない。
    /// </summary>
    public sealed class TextureAssetEditorProvider : IAssetEditorProvider
    {
        private readonly IAssetManager _assets;
        private readonly IUndoService? _undo;
        private readonly IClipboardService? _clipboard;

        public TextureAssetEditorProvider(IAssetManager assets, IUndoService? undo, IClipboardService? clipboard)
        {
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
                await _assets.LoadAssetAsync(new AssetId<Texture2DAsset>(request.AssetId));
            Texture2DAsset texture = _assets.TryGet(handle, out Texture2DAsset loaded)
                ? loaded
                : new Texture2DAsset { Name = Path.GetFileNameWithoutExtension(request.VirtualPath) };

            Window? owner = (Application.Current?.ApplicationLifetime as IClassicDesktopStyleApplicationLifetime)?.MainWindow;
            TextureAssetEditorWindow.Show(owner, _undo, request.VirtualPath, texture, _clipboard, _assets);
        }
    }
}
