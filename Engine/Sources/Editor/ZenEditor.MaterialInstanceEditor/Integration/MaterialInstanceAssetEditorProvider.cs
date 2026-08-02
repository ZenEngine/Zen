using System;
using System.Collections.Generic;
using System.Threading.Tasks;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Controls.ApplicationLifetimes;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.Extensibility;
using ZenEditor.Ipc;
using ZenEditor.Material;

namespace ZenEditor.MaterialInstanceEditor.Integration
{
    /// <summary>コンテンツブラウザで Material Instance(.znasset)を開いたときの振り分け先。</summary>
    public sealed class MaterialInstanceAssetEditorProvider : IAssetEditorProvider
    {
        private readonly IAssetManager _assets;
        private readonly IAssetRegistry _registry;
        private readonly IContentMount _mount;
        private readonly RuntimeChannel? _channel;
        private readonly ZenEditor.RuntimePreview.AssetPreviewService? _preview;
        private readonly UI.Services.IThumbnailService? _thumbnails;
        private readonly ILogService? _log;

        /// <summary>開いている窓(同一アセットの二重オープンは前面化。UE 流 — 窓を増やさない)。</summary>
        private readonly Dictionary<AssetId, Window> _open = new();

        public MaterialInstanceAssetEditorProvider(
            IAssetManager assets, IAssetRegistry registry, IContentMount mount,
            RuntimeChannel? channel = null,
            ZenEditor.RuntimePreview.AssetPreviewService? preview = null,
            UI.Services.IThumbnailService? thumbnails = null,
            ILogService? log = null)
        {
            _assets = assets;
            _registry = registry;
            _mount = mount;
            _channel = channel;
            _preview = preview;
            _thumbnails = thumbnails;
            _log = log;
        }

        public Type AssetType => typeof(MaterialInstanceAsset);

        public async Task OpenAsync(AssetEditorRequest request)
        {
            if (_open.TryGetValue(request.AssetId, out Window? existing))
            {
                existing.Activate();
                return;
            }

            AssetHandle<MaterialInstanceAsset> handle =
                await _assets.LoadAssetAsync(new AssetId<MaterialInstanceAsset>(request.AssetId));
            if (!_assets.TryGet(handle, out MaterialInstanceAsset instance))
            {
                return; // id 未解決 / 型不一致
            }

            Window? owner =
                (Application.Current?.ApplicationLifetime as IClassicDesktopStyleApplicationLifetime)?.MainWindow;
            Window window = MaterialInstanceEditorLauncher.OpenAsset(
                owner, request.VirtualPath, instance, request.AssetId,
                _assets, _registry, _mount, _channel, _preview, _thumbnails, _log);

            AssetId id = request.AssetId;
            _open[id] = window;
            window.Closed += (_, _) => _open.Remove(id);
        }
    }
}
