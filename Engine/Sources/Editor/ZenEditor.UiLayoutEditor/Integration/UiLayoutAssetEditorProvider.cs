using System;
using System.Threading.Tasks;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Controls.ApplicationLifetimes;
using ZenEditor.Core.Assets;
using ZenEditor.UI;
using ZenEditor.AssetTools;
using ZenEditor.Reflection;

namespace ZenEditor.UiLayoutEditor.Integration
{
    /// <summary>コンテンツブラウザで .znasset(UI レイアウト)を開いたときの振り分け先。</summary>
    public sealed class UiLayoutAssetEditorProvider : IAssetEditorProvider
    {
        private readonly IAssetManager _assets;
        private readonly TypeRegistry _registry;

        public UiLayoutAssetEditorProvider(IAssetManager assets, TypeRegistry registry)
        {
            _assets = assets;
            _registry = registry;
        }

        public Type AssetType => typeof(UiLayoutAsset);

        public async Task OpenAsync(AssetEditorRequest request)
        {
            AssetHandle<UiLayoutAsset> handle =
                await _assets.LoadAssetAsync(new AssetId<UiLayoutAsset>(request.AssetId));
            UiLayoutAsset layout = _assets.TryGet(handle, out UiLayoutAsset loaded) ? loaded : new UiLayoutAsset();

            Window? owner =
                (Application.Current?.ApplicationLifetime as IClassicDesktopStyleApplicationLifetime)?.MainWindow;
            UiLayoutEditorLauncher.OpenAsset(owner, request.VirtualPath, layout, _registry, _assets);
        }
    }
}
