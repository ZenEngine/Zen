using System;
using System.Threading.Tasks;
using Microsoft.Extensions.DependencyInjection;
using ZenEditor.AssetTools;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Modules;
using ZenEditor.Core.Services;
using ZenEditor.Curve;
using ZenEditor.CurveEditor.ViewModels;
using ZenEditor.CurveEditor.Views;
using ZenEditor.UI;

namespace ZenEditor.CurveEditor.Integration
{
    /// <summary>カーブ資産エディタ(タブ)を本体へ組み込むモジュール(DI 構築前)。</summary>
    [Module(ModuleKind.Editor)]
    public sealed class CurveEditorModule : IModule
    {
        public void RegisterServices(IServiceCollection services)
        {
            services.AddSingleton<IModuleContribution, CurveEditorContribution>();
            // 埋め込みカーブ(RuntimeFloatCurve 等のコンポーネントフィールド)の詳細パネル編集子。
            services.AddSingleton<ZenEditor.DetailPanel.IPropertyEditorRegistration, Embedded.RuntimeCurvePropertyEditorRegistration>();
            // サムネイル(Float/Vector = 形、Color = グラデーション)。ランタイムを通さずエディタ内で描く。
            services.AddSingleton<ILocalThumbnailRenderer, Thumbnails.CurveThumbnailRenderer>();
        }
    }

    /// <summary>
    /// 配線(DI 構築後)。アセット型(3 型 + factory + cooker)は <c>ZenEditor.Curve</c> が登録済みなので、
    /// ここは「開く経路」= 型ごとの <see cref="IAssetEditorProvider"/> の登録だけ(振り分けは具象型で引かれる)。
    /// </summary>
    public sealed class CurveEditorContribution : IModuleContribution
    {
        private readonly IAssetEditorService _editors;
        private readonly IServiceProvider _services;

        public CurveEditorContribution(IAssetEditorService editors, IServiceProvider services)
        {
            _editors = editors;
            _services = services;
        }

        public void Contribute()
        {
            _editors.RegisterProvider(new CurveAssetEditorProvider<CurveFloatAsset>(_services));
            _editors.RegisterProvider(new CurveAssetEditorProvider<CurveVectorAsset>(_services));
            _editors.RegisterProvider(new CurveAssetEditorProvider<CurveLinearColorAsset>(_services));
        }
    }

    /// <summary>コンテンツブラウザでカーブ資産(.znasset)を開いたときの振り分け先(3 型で同じ実装)。</summary>
    public sealed class CurveAssetEditorProvider<TAsset> : IAssetEditorProvider
        where TAsset : CurveAssetBase
    {
        private readonly IServiceProvider _services;

        public CurveAssetEditorProvider(IServiceProvider services) => _services = services;

        public Type AssetType => typeof(TAsset);

        public async Task OpenAsync(AssetEditorRequest request)
        {
            // 同一アセットの二重オープンは前面化(タブの dedupeKey = AssetId)。
            if (EditorTabWindow.TryActivateExisting(request.AssetId))
            {
                return;
            }
            var assets = _services.GetRequiredService<IAssetManager>();
            AssetHandle<TAsset> handle = await assets.LoadAssetAsync<TAsset>(request.AssetId);
            if (!assets.TryGet(handle, out TAsset asset))
            {
                return; // id 未解決 / 型不一致
            }
            Open(request.VirtualPath, asset, request.AssetId);
        }

        public EditorTab Open(string virtualPath, TAsset asset, AssetId assetId)
        {
            var vm = new CurveAssetEditorViewModel(
                _services.GetRequiredService<IAssetManager>(),
                _services.GetService<ILogService>());
            vm.SetAsset(asset, assetId, virtualPath);
            var view = new CurveAssetEditorView { DataContext = vm };
            return EditorTabWindow.Open(view, vm, assetId.IsValid ? (object)assetId : null);
        }
    }
}
