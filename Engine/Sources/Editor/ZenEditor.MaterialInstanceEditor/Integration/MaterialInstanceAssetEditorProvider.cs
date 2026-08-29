using System;
using System.Threading.Tasks;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.DetailPanel;
using ZenEditor.UI;
using ZenEditor.AssetTools;
using ZenEditor.Material;

namespace ZenEditor.MaterialInstanceEditor.Integration
{
    /// <summary>コンテンツブラウザで Material Instance(.znasset)を開いたときの振り分け先。</summary>
    public sealed class MaterialInstanceAssetEditorProvider : IAssetEditorProvider
    {
        private readonly IAssetManager _assets;
        private readonly IAssetRegistry _registry;
        private readonly IContentMount _mount;
        private readonly ZenEditor.RuntimePreview.IPreviewCommands? _previewCommands;
        private readonly ZenEditor.RuntimePreview.AssetPreviewService? _preview;
        private readonly IPropertyEditorRegistry _propertyEditors; // 必須(DI singleton。野良 new 禁止)
        private readonly ZenEditor.DetailPanel.Customization.IDetailCustomizationRegistry? _customizations;
        private readonly ILogService? _log;

        public MaterialInstanceAssetEditorProvider(
            IAssetManager assets, IAssetRegistry registry, IContentMount mount,
            IPropertyEditorRegistry propertyEditors,
            ZenEditor.RuntimePreview.IPreviewCommands? previewCommands = null,
            ZenEditor.RuntimePreview.AssetPreviewService? preview = null,
            ILogService? log = null,
            ZenEditor.DetailPanel.Customization.IDetailCustomizationRegistry? customizations = null)
        {
            _assets = assets;
            _registry = registry;
            _mount = mount;
            _propertyEditors = propertyEditors;
            _customizations = customizations;
            _previewCommands = previewCommands;
            _preview = preview;
            _log = log;
        }

        public Type AssetType => typeof(MaterialInstanceAsset);

        public async Task OpenAsync(AssetEditorRequest request)
        {
            // 同一アセットの二重オープンは前面化(タブの dedupeKey = AssetId。UE 流 — 窓を増やさない)。
            if (EditorTabWindow.TryActivateExisting(request.AssetId))
            {
                return;
            }

            AssetHandle<MaterialInstanceAsset> handle =
                await _assets.LoadAssetAsync(new AssetId<MaterialInstanceAsset>(request.AssetId));
            if (!_assets.TryGet(handle, out MaterialInstanceAsset instance))
            {
                return; // id 未解決 / 型不一致
            }

            MaterialInstanceEditorLauncher.OpenAsset(
                request.VirtualPath, instance, request.AssetId,
                _assets, _registry, _mount, _propertyEditors, _previewCommands, _preview, _log, _customizations);
        }
    }
}
