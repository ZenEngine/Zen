using System;
using System.Threading.Tasks;
using Microsoft.Extensions.DependencyInjection;
using ZenEditor.AssetTools;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Modules;
using ZenEditor.Core.Services;
using ZenEditor.Reflection.Entities;
using ZenEditor.Sequence;
using ZenEditor.SequenceEditor.ViewModels;
using ZenEditor.SequenceEditor.Views;
using ZenEditor.UI;

namespace ZenEditor.SequenceEditor.Integration
{
    /// <summary>Sequence エディタ(タブ)を本体へ組み込むモジュール(DI 構築前)。</summary>
    [Module(ModuleKind.Editor)]
    public sealed class SequenceEditorModule : IModule
    {
        public void RegisterServices(IServiceCollection services)
        {
            services.AddSingleton<IModuleContribution, SequenceEditorContribution>();
        }
    }

    /// <summary>
    /// 配線(DI 構築後)。アセット型('SEQN' + factory/cooker)は <c>ZenEditor.Sequence</c> が登録済みなので、
    /// ここは「開く経路」= <see cref="IAssetEditorProvider"/> の登録だけ。
    /// </summary>
    public sealed class SequenceEditorContribution : IModuleContribution
    {
        private readonly IAssetEditorService _editors;
        private readonly IServiceProvider _services;

        public SequenceEditorContribution(IAssetEditorService editors, IServiceProvider services)
        {
            _editors = editors;
            _services = services;
        }

        public void Contribute()
        {
            _editors.RegisterProvider(new SequenceAssetEditorProvider(_services));
        }
    }

    /// <summary>コンテンツブラウザで Sequence(.znasset)を開いたときの振り分け先。</summary>
    public sealed class SequenceAssetEditorProvider : IAssetEditorProvider
    {
        private readonly IServiceProvider _services;

        public SequenceAssetEditorProvider(IServiceProvider services) => _services = services;

        public Type AssetType => typeof(SequenceAsset);

        public async Task OpenAsync(AssetEditorRequest request)
        {
            // 同一アセットの二重オープンは前面化(タブの dedupeKey = AssetId)。
            if (EditorTabWindow.TryActivateExisting(request.AssetId))
            {
                return;
            }
            var assets = _services.GetRequiredService<IAssetManager>();
            AssetHandle<SequenceAsset> handle = await assets.LoadAssetAsync<SequenceAsset>(request.AssetId);
            if (!assets.TryGet(handle, out SequenceAsset asset))
            {
                return; // id 未解決 / 型不一致
            }
            Open(request.VirtualPath, asset, request.AssetId);
        }

        public EditorTab Open(string virtualPath, SequenceAsset asset, AssetId assetId)
        {
            var vm = new SequenceEditorViewModel(
                _services.GetRequiredService<IAssetManager>(),
                _services.GetRequiredService<IAssetRegistry>(),
                _services.GetRequiredService<IAssetTypeRegistry>(),
                _services.GetService<ISceneService>(),
                _services.GetService<ISelectionService>(),
                _services.GetService<EntityFactory>(),
                _services.GetService<IThumbnailService>(),
                _services.GetService<ILogService>());
            vm.SetAsset(asset, assetId, virtualPath);
            var view = new SequenceEditorView { DataContext = vm };
            EditorTab tab = EditorTabWindow.Open(view, vm, assetId.IsValid ? (object)assetId : null);
            tab.Icon = AssetTypeIcons.ResolveOptional(AssetTypeId.Of(typeof(SequenceAsset)));
            return tab;
        }
    }
}
