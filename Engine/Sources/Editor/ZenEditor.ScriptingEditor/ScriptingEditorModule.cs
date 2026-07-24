using Microsoft.Extensions.DependencyInjection;
using ZenEditor.Core.Modules;

namespace ZenEditor.ScriptingEditor
{
    /// <summary>
    /// C# ゲームスクリプト([Component])のエディタ統合を登録するモジュール。
    /// Tools > Scripts(作成/ビルド/IDE)、.cs のダブルクリック(外部 IDE)、scripts.schema.json のライブ反映。
    /// エディタ拡張スクリプト(Python)の <c>ZenEditor.Scripting</c> とは別ドメイン。
    /// </summary>
    [Module(ModuleKind.Editor)]
    public sealed class ScriptingEditorModule : IModule
    {
        public void RegisterServices(IServiceCollection services)
        {
            services.AddSingleton<IModuleContribution, ScriptingContribution>();
        }
    }
}
