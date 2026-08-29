using Microsoft.Extensions.DependencyInjection;
using ZenEditor.Core.Modules;
using ZenEditor.DetailPanel.Customization;
using ZenEditor.MaterialEditor.ViewModels;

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
            // Custom ノードの Code(Slang)編集子。DetailPanel の共有 registry には入れず、
            // クラス Id 限定の customization として宣言する(他エディタへ漏れない)。
            services.AddSingleton<IDetailCustomizationRegistration, CustomNodeDetailsRegistration>();
        }
    }
}
