using Microsoft.Extensions.DependencyInjection;
using ZenEditor.ContentsBrowser.ViewModels;
using ZenEditor.Core.Modules;

namespace ZenEditor.ContentsBrowser.Services
{
    /// <summary>コンテンツブラウザの ViewModel を登録するモジュール(データ層は Core の ContentSourceRegistry)。</summary>
    public sealed class ContentBrowserModule : IModule
    {
        public void RegisterServices(IServiceCollection services)
        {
            services.AddSingleton<DirectoryTreeViewModel>();
            services.AddSingleton<AssetViewModel>();
            services.AddSingleton<ContentBrowserViewModel>();
        }
    }
}
