using System;
using System.Collections.Generic;
using ZenEditor.Core;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Modules;
using ZenEditor.Core.Plugins;

namespace ZenEditor.CLI
{
    /// <summary>
    /// zen CLI のプラグイン読み込み(Docs/Design/Plugins.md §3・§5)。解決結果(ResolvedPlugins.json)で有効なプラグインの
    /// Editor モジュールのうち、ヘッドレスで使える <see cref="ModuleKind.Runtime"/> の <see cref="IModule"/> だけを読む。
    /// プロジェクトの選択とビルドの食い違い・無効な依存は stderr へ警告する(CLI はエージェントも使うので対話しない。
    /// 聞くのはエディタがプロジェクトを開くとき)。
    /// </summary>
    internal static class PluginLoading
    {
        public static IReadOnlyList<PluginModuleLoadResult> LoadForCli(ZenProject project)
        {
            string? engineRoot = EngineTools.EngineRootDir;
            if (engineRoot == null)
            {
                return Array.Empty<PluginModuleLoadResult>();
            }
            if (!ResolvedPlugins.TryLoad(engineRoot, out ResolvedPlugins? resolved, out string? error))
            {
                Console.Error.WriteLine($"warning: プラグイン: {error}");
                return Array.Empty<PluginModuleLoadResult>();
            }

            foreach (string line in resolved!.CompareWith(project.Plugins).Describe())
            {
                Console.Error.WriteLine($"warning: プラグイン: {line}");
            }
            IReadOnlyList<PluginModuleLoadResult> results = PluginModuleLoader.Load(resolved, ModuleKind.Runtime);
            foreach (PluginModuleLoadResult result in results)
            {
                if (result.Error != null)
                {
                    Console.Error.WriteLine($"warning: プラグイン {result.Plugin} のモジュール {result.Module} を読めません: {result.Error}");
                }
            }
            return results;
        }
    }
}
