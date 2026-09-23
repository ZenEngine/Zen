using System;
using System.Threading.Tasks;
using Microsoft.Extensions.DependencyInjection;
using ZenEditor.AssetTools;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Modules;
using ZenEditor.Core.Services;
using ZenEditor.Effect;
using ZenEditor.Effect.Modules;
using ZenEditor.EffectEditor.ViewModels;
using ZenEditor.EffectEditor.Views;
using ZenEditor.UI;
using ZenEditor.Core.Sync;
using ZenEditor.Ipc;
using ZenEditor.RuntimePreview;

namespace ZenEditor.EffectEditor.Integration
{
    /// <summary>Effect 資産エディタ(タブ)を本体へ組み込むモジュール(DI 構築前)。</summary>
    [Module(ModuleKind.Editor)]
    public sealed class EffectEditorModule : IModule
    {
        public void RegisterServices(IServiceCollection services)
        {
            services.AddSingleton<IModuleContribution, EffectEditorContribution>();
            // プレビュー指標の受け口(RuntimeChannel.On は型ごとに 1 つ = 全タブで共有)。解決はプレビューを開くときだけ。
            services.AddSingleton<EffectPreviewMessages>();
        }
    }

    /// <summary>配線(DI 構築後)。資産型・factory・cooker は <c>ZenEditor.Effect</c> が登録済みなので、ここは開く経路だけ。</summary>
    public sealed class EffectEditorContribution : IModuleContribution
    {
        private readonly IAssetEditorService _editors;
        private readonly IServiceProvider _services;

        public EffectEditorContribution(IAssetEditorService editors, IServiceProvider services)
        {
            _editors = editors;
            _services = services;
        }

        public void Contribute() => _editors.RegisterProvider(new EffectEditorProvider(_services));
    }

    /// <summary>
    /// コンテンツブラウザで Effect(.znasset)を開いたときの振り分け先。プレビューは埋め込みランタイムのある本体
    /// (AssetPreviewService と RuntimeChannel が DI にある)だけで結ぶ。テストやヘッドレスでは編集だけ。
    /// </summary>
    public sealed class EffectEditorProvider : IAssetEditorProvider
    {
        private readonly IServiceProvider _services;

        public EffectEditorProvider(IServiceProvider services) => _services = services;

        public Type AssetType => typeof(EffectAsset);

        public async Task OpenAsync(AssetEditorRequest request)
        {
            if (EditorTabWindow.TryActivateExisting(request.AssetId))
            {
                return;
            }
            var assets = _services.GetRequiredService<IAssetManager>();
            AssetHandle<EffectAsset> handle = await assets.LoadAssetAsync<EffectAsset>(request.AssetId);
            if (!assets.TryGet(handle, out EffectAsset asset))
            {
                return;
            }
            Open(request.VirtualPath, asset, request.AssetId);
        }

        public EditorTab Open(string virtualPath, EffectAsset asset, AssetId assetId)
        {
            ILogService? log = _services.GetService<ILogService>();
            var vm = new EffectEditorViewModel(_services.GetRequiredService<IAssetManager>(), log);
            // モジュールは開くたびに読み直す(.slang を書き換えてから開き直せば反映される)。
            vm.SetAsset(asset, assetId, virtualPath, EffectModuleLibrary.Load());
            var view = new EffectEditorView { DataContext = vm };
            EditorTab tab = EditorTabWindow.Open(view, vm, assetId.IsValid ? (object)assetId : null);

            if (_services.GetService<AssetPreviewService>() is { } preview && _services.GetService<RuntimeChannel>() is { } channel)
            {
                EffectPreviewSession.Attach(vm, view, tab, assetId, preview, channel,
                    _services.GetService<SceneSyncService>(), _services.GetRequiredService<EffectPreviewMessages>(), log);
            }
            else
            {
                view.SetPreviewPlaceholder("PREVIEW (runtime not available)");
            }
            return tab;
        }
    }
}
