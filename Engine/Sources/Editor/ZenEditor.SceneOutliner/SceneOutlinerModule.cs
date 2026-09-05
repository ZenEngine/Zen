using Microsoft.Extensions.DependencyInjection;
using ZenEditor.Core.Modules;
using ZenEditor.SceneOutliner.Integration;
using ZenEditor.SceneOutliner.ViewModels;
using ZenEditor.UI.Panes;

namespace ZenEditor.SceneOutliner
{
    /// <summary>シーンアウトライナーのサービス・ViewModel・貢献(コマンド/メニュー)を登録するモジュール。</summary>
    [Module(ModuleKind.Editor)]
    public sealed class SceneOutlinerModule : IModule
    {
        public void RegisterServices(IServiceCollection services)
        {
            // ペイン VM は transient。生成はペイン単位スコープ(IPaneFactory)で行い、閉じたらスコープごと破棄。
            services.AddTransient<SceneOutlinerViewModel>();
            services.AddSingleton<IPaneFactory<SceneOutlinerViewModel>, ScopedPaneFactory<SceneOutlinerViewModel>>();

            // アウトライナー機能の配線は App ではなくこのモジュールが所有する(1 機能 = 自前の貢献)。
            services.AddSingleton<IModuleContribution, OutlinerContribution>();
            services.AddSingleton<IModuleContribution, OutlinerStressContribution>(); // 巨大ツリーの負荷試験(Debug メニュー)
        }
    }
}
