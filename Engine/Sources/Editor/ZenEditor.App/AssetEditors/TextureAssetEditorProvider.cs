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
        private readonly AssetManager _assets;
        private readonly IUndoService? _undo;

        public TextureAssetEditorProvider(AssetManager assets, IUndoService? undo)
        {
            _assets = assets;
            _undo = undo;
        }

        public Type AssetType => typeof(Texture2DAsset);

        public System.Threading.Tasks.Task OpenAsync(AssetEditorRequest request)
        {
            // .znasset の payload から保存済みプロパティ + ピクセルを復元。読めなければ既定値で開く。
            IAsset? loaded = request.RealPath != null ? _assets.Load(request.RealPath) : null;
            var texture = loaded as Texture2DAsset
                ?? new Texture2DAsset { Name = Path.GetFileNameWithoutExtension(request.VirtualPath) };

            Window? owner = (Application.Current?.ApplicationLifetime as IClassicDesktopStyleApplicationLifetime)?.MainWindow;
            TextureAssetEditorWindow.Show(owner, _undo, request.VirtualPath, texture);
            return System.Threading.Tasks.Task.CompletedTask; // ウィンドウ生成のみ=同期完結
        }
    }
}
