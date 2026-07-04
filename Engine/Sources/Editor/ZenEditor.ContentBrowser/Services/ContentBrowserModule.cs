using Microsoft.Extensions.DependencyInjection;
using ZenEditor.ContentBrowser.ViewModels;
using ZenEditor.Core.Modules;
using ZenEditor.Core.Services;

namespace ZenEditor.ContentBrowser.Services
{
    /// <summary>コンテンツブラウザの ViewModel を登録するモジュール(データ層は Core の ContentSourceRegistry)。</summary>
    public sealed class ContentBrowserModule : IModule
    {
        public void RegisterServices(IServiceCollection services)
        {
            services.AddSingleton<DirectoryTreeViewModel>();
            services.AddSingleton<AssetViewModel>();
            services.AddSingleton<ContentBrowserViewModel>();
            // 詳細パネル等からの「アセットを表示」依頼の受け口(同一 singleton を seam として公開)。
            services.AddSingleton<IContentBrowserNavigator>(sp => sp.GetRequiredService<ContentBrowserViewModel>());
        }
    }
}
