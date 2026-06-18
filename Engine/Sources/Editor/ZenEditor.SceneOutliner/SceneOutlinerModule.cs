using Microsoft.Extensions.DependencyInjection;
using ZenEditor.Core.Modules;
using ZenEditor.SceneOutliner.ViewModels;

namespace ZenEditor.SceneOutliner
{
    /// <summary>シーンアウトライナーのサービス・ViewModel を登録するモジュール。</summary>
    public sealed class SceneOutlinerModule : IModule
    {
        public void RegisterServices(IServiceCollection services)
        {
            services.AddSingleton<SceneOutlinerViewModel>();
        }
    }
}
