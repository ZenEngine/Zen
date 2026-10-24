using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Reflection;
using System.Runtime.Loader;
using ZenEditor.Core.Modules;

namespace ZenEditor.Core.Plugins
{
    /// <summary>1 つのプラグインモジュールの読み込み結果(失敗も黙らせずに返す)。<see cref="Assembly"/> は失敗時 null。</summary>
    public sealed record PluginModuleLoadResult(
        string Plugin, string Module, string DllPath, Assembly? Assembly, IReadOnlyList<IModule> Modules, string? Error);

    /// <summary>
    /// 解決結果(<see cref="ResolvedPlugins"/>)で有効なプラグインの Editor モジュールを読み、<see cref="IModule"/> を集める
    /// (エディタ本体と zen CLI の共通の入口。Docs/Design/Plugins.md §5)。
    /// <para>
    /// 既定のコンテキストへ読む(本体同梱の Core / UI / Ipc の型を共有する)。アンロードは無い(反映は再起動)。
    /// <see cref="IModule"/> は <see cref="ModuleAttribute"/> の kind で絞る。属性の無いものは UI 前提の <see cref="ModuleKind.Editor"/> 扱い
    /// (ヘッドレスの CLI では読まない)。UI の型を引く型がヘッドレスで読めないのは想定内なので、読めた型だけを見る
    /// (<see cref="ModuleDiscovery"/> と同じ扱い)。
    /// </para>
    /// </summary>
    public static class PluginModuleLoader
    {
        public static IReadOnlyList<PluginModuleLoadResult> Load(ResolvedPlugins resolved, params ModuleKind[] kinds)
        {
            var wanted = new HashSet<ModuleKind>(kinds);
            var results = new List<PluginModuleLoadResult>();
            foreach ((ResolvedPlugin plugin, string module, string dll) in resolved.EnabledEditorModules())
            {
                if (!File.Exists(dll))
                {
                    results.Add(new PluginModuleLoadResult(plugin.Name, module, dll, null, Array.Empty<IModule>(),
                        $"{dll} がありません(エディタのソリューションをビルドしてください)。"));
                    continue;
                }
                try
                {
                    Assembly assembly = AssemblyLoadContext.Default.LoadFromAssemblyPath(dll);
                    var modules = new List<IModule>();
                    foreach (Type type in LoadableTypes(assembly).OrderBy(static t => t.FullName, StringComparer.Ordinal))
                    {
                        if (type is not { IsClass: true, IsAbstract: false } || !typeof(IModule).IsAssignableFrom(type))
                        {
                            continue;
                        }
                        ModuleKind kind = type.GetCustomAttribute<ModuleAttribute>()?.Kind ?? ModuleKind.Editor;
                        if (wanted.Contains(kind) && Activator.CreateInstance(type) is IModule instance)
                        {
                            modules.Add(instance);
                        }
                    }
                    results.Add(new PluginModuleLoadResult(plugin.Name, module, dll, assembly, modules, null));
                }
                catch (Exception ex) when (ex is BadImageFormatException or FileLoadException or FileNotFoundException
                    or MissingMethodException or TargetInvocationException)
                {
                    results.Add(new PluginModuleLoadResult(plugin.Name, module, dll, null, Array.Empty<IModule>(), ex.Message));
                }
            }
            return results;
        }

        private static IEnumerable<Type> LoadableTypes(Assembly assembly)
        {
            try
            {
                return assembly.GetTypes();
            }
            catch (ReflectionTypeLoadException ex)
            {
                return ex.Types.Where(static type => type != null)!;
            }
        }
    }
}
