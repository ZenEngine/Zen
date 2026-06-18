using Microsoft.Extensions.DependencyInjection;
using ZenEditor.App.ViewModels;
using ZenEditor.App.Viewport;
using ZenEditor.Core.Modules;
using ZenEditor.Extensibility;
using ZenEditor.Ipc;

namespace ZenEditor.App
{
    /// <summary>ホスト(App)が提供するサービスと拡張基盤を登録するモジュール。</summary>
    public sealed class AppModule : IModule
    {
        public void RegisterServices(IServiceCollection services)
        {
            // 拡張基盤（ホストが所有）
            services.AddSingleton<IMenuService, MenuService>();
            services.AddSingleton<IAssetEditorService, AssetEditorService>();

            // ホスト固有
            services.AddSingleton<RuntimeIpc>();
            services.AddSingleton<ViewportService>();
            services.AddSingleton<MainWindowViewModel>();
        }
    }
}
