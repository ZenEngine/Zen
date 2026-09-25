using System;
using System.Threading.Tasks;
using Microsoft.Extensions.DependencyInjection;
using ZenEditor.AssetTools;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.DetailPanel;
using ZenEditor.Reflection;
using ZenEditor.RuntimePreview;
using ZenEditor.UI;
using ZenEditor.UiLayout;
using ZenEditor.UiLayoutEditor.ViewModels;
using ZenEditor.UiLayoutEditor.Views;

namespace ZenEditor.UiLayoutEditor.Integration
{
    /// <summary>コンテンツブラウザで UI レイアウト(.znasset)を開いたときの振り分け先。タブで開く。</summary>
    public sealed class UiLayoutAssetEditorProvider : IAssetEditorProvider
    {
        private readonly IServiceProvider _services;

        public UiLayoutAssetEditorProvider(IServiceProvider services) => _services = services;

        public Type AssetType => typeof(UiLayoutAsset);

        public async Task OpenAsync(AssetEditorRequest request)
        {
            // 同一アセットの二重オープンは前面化(タブの dedupeKey = AssetId)。
            if (EditorTabWindow.TryActivateExisting(request.AssetId))
            {
                return;
            }
            var assets = _services.GetRequiredService<IAssetManager>();
            AssetHandle<UiLayoutAsset> handle = await assets.LoadAssetAsync<UiLayoutAsset>(request.AssetId);
            if (!assets.TryGet(handle, out UiLayoutAsset layout))
            {
                return; // id 未解決 / 型不一致
            }
            Open(request.VirtualPath, layout, request.AssetId);
        }

        public EditorTab Open(string virtualPath, UiLayoutAsset asset, AssetId assetId)
        {
            var vm = new UiLayoutEditorViewModel(
                asset,
                _services.GetRequiredService<TypeRegistry>(),
                _services.GetRequiredService<IUiWidgetCatalog>(),
                _services.GetRequiredService<IAssetManager>(),
                assetId,
                virtualPath,
                _services.GetService<IPropertyEditorRegistry>(),
                _services.GetService<IClipboardService>(),
                _services.GetService<ILogService>());
            var view = new UiLayoutEditorView { DataContext = vm };
            EditorTab tab = EditorTabWindow.Open(view, vm, assetId.IsValid ? (object)assetId : null);

            // ライブプレビューは埋め込みランタイムのある本体(AssetPreviewService と IUiLayoutPreviewChannel が DI にある)だけで結ぶ。
            // テストやヘッドレスでは編集だけ。
            if (_services.GetService<AssetPreviewService>() is { } preview
                && _services.GetService<IUiLayoutPreviewChannel>() is { } channel)
            {
                view.SetPreviewPlaceholder(null);
                UiLayoutPreviewSession.Attach(vm, view, tab, preview, channel, _services.GetService<ILogService>());
            }
            else
            {
                view.SetPreviewPlaceholder("PREVIEW (runtime not available)");
            }
            return tab;
        }
    }
}
