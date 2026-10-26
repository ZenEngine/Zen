using System;
using System.Threading.Tasks;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Controls.ApplicationLifetimes;
using ZenEditor.Core.Assets;
using ZenEditor.DetailPanel;
using ZenEditor.UI;
using ZenEditor.AssetTools;
using ZenEditor.Reflection.Entities;

namespace ZenEditor.PrefabEditor.Integration
{
    /// <summary>コンテンツブラウザで Prefab(.znasset)を開いたときの振り分け先。</summary>
    public sealed class PrefabAssetEditorProvider : IAssetEditorProvider
    {
        private readonly IAssetManager _assets;
        private readonly EntityFactory _entities;
        private readonly IPropertyEditorRegistry _propertyEditors; // 必須(DI singleton。野良 new 禁止)
        private readonly ZenEditor.DetailPanel.Customization.IDetailCustomizationRegistry? _customizations;
        private readonly ZenEditor.RuntimePreview.AssetPreviewService? _preview;
        private readonly ZenEditor.UI.IClipboardService? _clipboard;
        private readonly ZenEditor.Core.Services.ILogService? _log;
        private readonly ZenEditor.RuntimePreview.IPreviewCommands? _previewCommands; // ビューポートツールバーの送信先
        private readonly Prefab.PrefabInstanceService? _instances; // 確定時のインスタンスへのライブ反映
        private readonly System.Collections.Generic.IEnumerable<IEntityDocumentExtension>? _extensions; // ネスト Prefab の実体化
        private readonly Prefab.PrefabLevelExtension? _prefabs; // 窓ローカルの詳細パネルへ上書き表示
        private readonly ZenEditor.Core.Services.IEntityActivationService? _activation; // ネスト Prefab のダブルクリック
        private readonly ZenEditor.Core.Services.IEntityDocumentRegistry? _documents; // 開いている文書の台帳(op がタブへ当てる)

        public PrefabAssetEditorProvider(
            IAssetManager assets, EntityFactory entities, IPropertyEditorRegistry propertyEditors,
            ZenEditor.RuntimePreview.AssetPreviewService? preview = null,
            ZenEditor.UI.IClipboardService? clipboard = null,
            ZenEditor.Core.Services.ILogService? log = null,
            ZenEditor.RuntimePreview.IPreviewCommands? previewCommands = null,
            ZenEditor.DetailPanel.Customization.IDetailCustomizationRegistry? customizations = null,
            Prefab.PrefabInstanceService? instances = null,
            System.Collections.Generic.IEnumerable<IEntityDocumentExtension>? extensions = null,
            Prefab.PrefabLevelExtension? prefabs = null,
            ZenEditor.Core.Services.IEntityActivationService? activation = null,
            ZenEditor.Core.Services.IEntityDocumentRegistry? documents = null)
        {
            _documents = documents;
            _instances = instances;
            _extensions = extensions;
            _prefabs = prefabs;
            _activation = activation;
            _assets = assets;
            _entities = entities;
            _propertyEditors = propertyEditors;
            _customizations = customizations;
            _preview = preview;
            _clipboard = clipboard;
            _log = log;
            _previewCommands = previewCommands;
        }

        public Type AssetType => typeof(Prefab.PrefabAsset);

        public async Task OpenAsync(AssetEditorRequest request)
        {
            AssetHandle<Prefab.PrefabAsset> handle =
                await _assets.LoadAssetAsync<Prefab.PrefabAsset>(request.AssetId);
            if (!_assets.TryGet(handle, out Prefab.PrefabAsset prefab))
            {
                return; // id 未解決 / 型不一致
            }

            Window? owner =
                (Application.Current?.ApplicationLifetime as IClassicDesktopStyleApplicationLifetime)?.MainWindow;
            PrefabEditorLauncher.OpenAsset(owner, request.VirtualPath, prefab, _entities, _propertyEditors, _assets,
                request.AssetId, _preview, _clipboard, _log, _previewCommands, _customizations, _instances,
                _extensions, _prefabs, _activation, _documents);
        }
    }
}
