using Microsoft.Extensions.DependencyInjection;
using ZenEditor.Core.Modules;

namespace ZenEditor.MaterialEditor.Integration
{
    /// <summary>
    /// マテリアルエディタ(UI)のモジュール。本体エディタへの統合(<see cref="MaterialEditorContribution"/>)を行う。
    /// 1モジュール=1コントリビュート。
    /// </summary>
    [Module(ModuleKind.Editor)]
    public sealed class MaterialEditorModule : IModule
    {
        public void RegisterServices(IServiceCollection services)
        {
            services.AddSingleton<IModuleContribution, MaterialEditorContribution>();
        }
    }
}
