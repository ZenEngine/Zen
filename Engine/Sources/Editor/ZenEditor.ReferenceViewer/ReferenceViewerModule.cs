using Microsoft.Extensions.DependencyInjection;
using ZenEditor.Core.Modules;

namespace ZenEditor.ReferenceViewer
{
    /// <summary>リファレンスビューア(コンテンツブラウザ右クリックからの参照グラフ窓)を登録するモジュール。</summary>
    [Module(ModuleKind.Editor)]
    public sealed class ReferenceViewerModule : IModule
    {
        public void RegisterServices(IServiceCollection services)
        {
            services.AddSingleton<IModuleContribution, ReferenceViewerContribution>();
        }
    }
}
