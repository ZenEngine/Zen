using System;
using System.IO;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Controls.ApplicationLifetimes;
using Microsoft.Extensions.DependencyInjection;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.Extensibility;

namespace ZenEditor.App.AssetEditors
{
    /// <summary>
    /// 独自アセット(.znasset)をダブルクリックすると Texture2DAsset の編集ウィンドウを開く。
    /// 後勝ち登録でプレースホルダを上書きする。当面は .znasset = Texture2D とみなす
    /// (将来はヘッダの型 ID で型別エディタへ振り分ける)。
    /// </summary>
    public sealed class TextureAssetEditorProvider : IAssetEditorProvider
    {
        private readonly IServiceProvider _services;

        public TextureAssetEditorProvider(IServiceProvider services) => _services = services;

        public Type AssetType => typeof(Texture2DAsset);

        public void Open(AssetEditorRequest request)
        {
            // payload 未対応のため既定値を表示・編集(インメモリ)。Name はファイル名から。
            var texture = new Texture2DAsset { Name = Path.GetFileNameWithoutExtension(request.VirtualPath) };

            Window? owner = (Application.Current?.ApplicationLifetime as IClassicDesktopStyleApplicationLifetime)?.MainWindow;
            TextureAssetEditorWindow.Show(owner, _services.GetService<IUndoService>(), request.VirtualPath, texture);
        }
    }
}
