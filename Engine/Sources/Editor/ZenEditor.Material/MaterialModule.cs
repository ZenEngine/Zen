using Microsoft.Extensions.DependencyInjection;
using ZenEditor.Core.Modules;

namespace ZenEditor.Material
{
    /// <summary>
    /// Material ドメインのモジュール。型レジストリへの自己登録(<see cref="MaterialContribution"/>)を行う。
    /// 1モジュール=1コントリビュート。
    /// </summary>
    [Module(ModuleKind.Runtime)]
    public sealed class MaterialModule : IModule
    {
        public void RegisterServices(IServiceCollection services)
        {
            services.AddSingleton<IModuleContribution, MaterialContribution>();
        }
    }
}
