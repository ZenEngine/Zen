using Microsoft.Extensions.DependencyInjection;
using ZenEditor.Core.Modules;
using ZenEditor.DetailPanel.ViewModels;

namespace ZenEditor.DetailPanel
{
    /// <summary>Details パネルの ViewModel を登録するモジュール。</summary>
    public sealed class DetailPanelModule : IModule
    {
        public void RegisterServices(IServiceCollection services)
        {
            services.AddSingleton<DetailPanelViewModel>();
        }
    }
}
