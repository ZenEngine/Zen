using Microsoft.Extensions.DependencyInjection;
using ZenEditor.Core.Modules;

namespace ZenEditor.UiLayoutEditor.Integration
{
    /// <summary>UI レイアウトエディタを本体へ組み込むモジュール(DI 構築前)。</summary>
    public sealed class UiLayoutEditorModule : IModule
    {
        public void RegisterServices(IServiceCollection services) =>
            services.AddSingleton<IModuleContribution, UiLayoutEditorContribution>();
    }
}
