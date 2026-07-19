using Microsoft.Extensions.DependencyInjection;
using ZenEditor.Core.Modules;
using ZenEditor.SceneOutliner.Integration;
using ZenEditor.SceneOutliner.ViewModels;

namespace ZenEditor.SceneOutliner
{
    /// <summary>シーンアウトライナーのサービス・ViewModel・貢献(コマンド/メニュー)を登録するモジュール。</summary>
    [Module(ModuleKind.Editor)]
    public sealed class SceneOutlinerModule : IModule
    {
        public void RegisterServices(IServiceCollection services)
        {
            services.AddSingleton<SceneOutlinerViewModel>();

            // アウトライナー機能の配線は App ではなくこのモジュールが所有する(1 機能 = 自前の貢献)。
            services.AddSingleton<IModuleContribution, OutlinerContribution>();
            services.AddSingleton<IModuleContribution, OutlinerStressContribution>(); // 巨大ツリーの負荷試験(Debug メニュー)
        }
    }
}
