using Microsoft.Extensions.DependencyInjection;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Modules;
using ZenEditor.Core.Services;
using ZenEditor.DetailPanel.Integration;
using ZenEditor.DetailPanel.ViewModels;

namespace ZenEditor.DetailPanel
{
    /// <summary>Details パネルの ViewModel・共有プロパティ編集子レジストリ・貢献を登録するモジュール。</summary>
    [Module(ModuleKind.Editor)]
    public sealed class DetailPanelModule : IModule
    {
        public void RegisterServices(IServiceCollection services)
        {
            // 詳細パネル共有のプロパティ編集子レジストリ。アセット参照ピッカーを差しておくことで、
            // C++ reflection の ResourceRef(TResourcePtr<T>)/ C# の AssetId<T> フィールドがアセットピッカーになる。
            // DetailPanelViewModel は IPropertyEditorRegistry を DI 注入で受け取る(未登録なら自前生成にフォールバック)。
            services.AddSingleton<IPropertyEditorRegistry>(sp =>
            {
                var registry = new PropertyEditorRegistry();
                var picker = new AssetReferencePropertyEditor(
                    sp.GetService<IAssetRegistry>(), sp.GetService<IAssetTypeRegistry>(),
                    sp.GetService<IContentBrowserNavigator>());
                registry.RegisterEditor(picker.Create);
                return registry;
            });
            services.AddSingleton<DetailPanelViewModel>();

            // 詳細パネル機能の配線はこのモジュールが所有する(1 機能 = 自前の貢献)。
            services.AddSingleton<IModuleContribution, DetailsContribution>();          // 値のコピー/ペースト
            services.AddSingleton<IModuleContribution, DetailPanelRefreshContribution>(); // document 編集(Undo 含む)→ パネル反映
        }
    }
}
