using Microsoft.Extensions.DependencyInjection;
using ZenEditor.ContentsBrowser.Models;
using ZenEditor.ContentsBrowser.ViewModels;
using ZenEditor.Core.Modules;

namespace ZenEditor.ContentsBrowser.Services
{
    /// <summary>コンテンツブラウザのサービス・ViewModel を登録するモジュール。</summary>
    public sealed class ContentBrowserModule : IModule
    {
        public void RegisterServices(IServiceCollection services)
        {
            services.AddSingleton<ContentBrowserDataProvider, ContentBrowserAssetDataProvider>();
            services.AddSingleton<ContentBrowserDataService>();
            services.AddSingleton<DirectoryTreeViewModel>();
            services.AddSingleton<AssetViewModel>();
            services.AddSingleton<ContentBrowserViewModel>();
        }
    }
}
