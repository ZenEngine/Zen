using Microsoft.Extensions.DependencyInjection;
using ZenEditor.Core.Modules;
using ZenEditor.Core.Services;

namespace ZenEditor.Scripting
{
    /// <summary>Python スクリプトホストを登録するモジュール。</summary>
    [Module(ModuleKind.Editor)]
    public sealed class ScriptingModule : IModule
    {
        public void RegisterServices(IServiceCollection services)
        {
            // 初期化(CPython ロード)は最初の使用時まで遅延させる。
            services.AddSingleton<IScriptHost, PythonHost>();
        }
    }
}
