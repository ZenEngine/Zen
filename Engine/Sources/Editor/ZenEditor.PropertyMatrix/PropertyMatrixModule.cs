using Microsoft.Extensions.DependencyInjection;
using ZenEditor.Core.Modules;

namespace ZenEditor.PropertyMatrix
{
    /// <summary>
    /// プロパティマトリクス(複数アセットのプロパティ一括編集窓)を登録するモジュール。
    /// 入口はコンテンツブラウザ右クリック > Property Matrix。
    /// </summary>
    [Module(ModuleKind.Editor)]
    public sealed class PropertyMatrixModule : IModule
    {
        public void RegisterServices(IServiceCollection services)
        {
            services.AddSingleton<IModuleContribution, PropertyMatrixContribution>();
        }
    }
}
