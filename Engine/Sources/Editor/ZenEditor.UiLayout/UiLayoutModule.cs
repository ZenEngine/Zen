using Microsoft.Extensions.DependencyInjection;
using ZenEditor.Core.Modules;

namespace ZenEditor.UiLayout
{
    /// <summary>
    /// UiLayout ドメイン(型 'UILY' = <c>UiLayoutAsset</c> + native cook 委譲 + .uilayout importer)を
    /// 基盤へ自己登録するモジュール(Material/Texture/Mesh と同格)。エディタ(階層+詳細)は
    /// <c>ZenEditor.UiLayoutEditor</c> 側。名前空間は <c>ZenEditor.Core.Assets</c> のまま、アセンブリだけ分離。
    /// </summary>
    [Module(ModuleKind.Runtime)]
    public sealed class UiLayoutModule : IModule
    {
        public void RegisterServices(IServiceCollection services) =>
            services.AddSingleton<IModuleContribution, UiLayoutContribution>();
    }
}
