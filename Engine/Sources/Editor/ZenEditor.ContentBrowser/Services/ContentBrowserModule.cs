using Microsoft.Extensions.DependencyInjection;
using ZenEditor.ContentBrowser.Integration;
using ZenEditor.ContentBrowser.ViewModels;
using ZenEditor.Core.Modules;
using ZenEditor.Core.Services;
using ZenEditor.UI.Panes;

namespace ZenEditor.ContentBrowser.Services
{
    /// <summary>コンテンツブラウザの ViewModel・貢献を登録するモジュール(データ層は Core の ContentSourceRegistry)。</summary>
    [Module(ModuleKind.Editor)]
    public sealed class ContentBrowserModule : IModule
    {
        public void RegisterServices(IServiceCollection services)
        {
            // ペイン VM は transient。実際の生成は IPaneFactory がペイン単位のスコープで行い、
            // 閉じたらスコープごと破棄する(root 解決だと provider 終了まで保持されるため)。
            services.AddTransient<DirectoryTreeViewModel>();
            services.AddTransient<AssetViewModel>();
            services.AddTransient<ContentBrowserViewModel>();
            services.AddSingleton<IPaneFactory<ContentBrowserViewModel>, ScopedPaneFactory<ContentBrowserViewModel>>();
            // 開いているペインの台帳と、「アセットを表示」依頼をアクティブなペインへ中継する受け口。
            services.AddSingleton<ContentBrowserPaneRegistry>();
            services.AddSingleton<IContentBrowserNavigator, ContentBrowserNavigatorBroker>();

            // コンテンツブラウザ機能の配線(コマンド/ショートカット/右クリック)はこのモジュールが所有する。
            services.AddSingleton<IModuleContribution, ContentBrowserContribution>();
        }
    }
}
