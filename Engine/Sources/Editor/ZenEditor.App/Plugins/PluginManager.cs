using System;
using System.Collections.Generic;
using Microsoft.Extensions.DependencyInjection;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Modules;
using ZenEditor.Core.Plugins;

namespace ZenEditor.App.Plugins
{
    /// <summary>
    /// エディタのプラグイン(Docs/Design/Plugins.md §5): 解決結果(ResolvedPlugins.json)で有効なプラグインの Editor モジュールを
    /// 読み、DI 構築前に隔離付きで RegisterServices する。本体モジュールは <c>ServiceConfig</c> 側が登録する。
    /// 読めなかったもの・例外は <see cref="Problems"/> に溜め、DI 構築後に Output Log へ出す(起動途中はまだログが無い)。
    /// </summary>
    internal sealed class PluginManager
    {
        private readonly List<IModule> _modules = new();
        private readonly List<System.Reflection.Assembly> _assemblies = new();
        private readonly List<string> _problems = new();

        public IReadOnlyList<IModule> Modules => _modules;

        public IReadOnlyList<string> Problems => _problems;

        public void LoadResolved()
        {
            string? engineRoot = EngineTools.EngineRootDir;
            if (engineRoot == null)
            {
                _problems.Add("エンジンのルート(binaries/tools)が見つからないので、プラグインを読みません。");
                return;
            }
            if (!ResolvedPlugins.TryLoad(engineRoot, out ResolvedPlugins? resolved, out string? error))
            {
                _problems.Add(error!);
                return;
            }
            foreach (PluginModuleLoadResult result in PluginModuleLoader.Load(resolved!, ModuleKind.Runtime, ModuleKind.Editor))
            {
                if (result.Error != null)
                {
                    _problems.Add($"プラグイン {result.Plugin} のモジュール {result.Module} を読めません: {result.Error}");
                }
                _modules.AddRange(result.Modules);
                if (result.Assembly != null && !_assemblies.Contains(result.Assembly))
                {
                    _assemblies.Add(result.Assembly);
                }
            }
        }

        public void RegisterAll(IServiceCollection services)
        {
            // プラグインが宣言した operation の契約を、エディタの制御 API のカタログへ載せる(Operations.md §6)。
            foreach (System.Reflection.Assembly assembly in _assemblies)
            {
                services.AddSingleton(new ZenEditor.Operations.Hosting.OperationContractAssembly(assembly));
            }
            // 外部コードは隔離(throw しても他プラグイン/本体を巻き込まない)。
            foreach (IModule module in _modules)
            {
                try
                {
                    module.RegisterServices(services);
                }
                catch (Exception ex)
                {
                    _problems.Add($"プラグインのモジュール {module.Name} の RegisterServices が失敗しました: {ex.Message}");
                }
            }
        }
    }
}
