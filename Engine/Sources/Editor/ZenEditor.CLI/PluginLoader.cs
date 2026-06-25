using System;
using System.Collections.Generic;
using System.IO;
using System.Reflection;
using ZenEditor.Core.Modules;

namespace ZenEditor.CLI
{
    /// <summary>
    /// project-scoped でプラグインアセンブリをロードする(.znproj の EnabledPlugins × 探索ディレクトリ)。
    /// 解決規約: <c>&lt;searchDir&gt;/&lt;id&gt;/&lt;id&gt;.dll</c>(無ければ <c>&lt;searchDir&gt;/&lt;id&gt;.dll</c>)。
    /// 反映は再起動運用なので <see cref="Assembly.LoadFrom"/>(非 collectible)で十分。共有コントラクト
    /// (Cli.Sdk / Core / System.CommandLine)は既に既定コンテキストにロード済みなので同一性が保たれる。
    /// </summary>
    internal static class PluginLoader
    {
        public static IReadOnlyList<Assembly> LoadEnabled(IEnumerable<string> enabledIds, IEnumerable<string> searchDirs)
        {
            var dirs = new List<string>(searchDirs);
            var loaded = new List<Assembly>();
            foreach (string id in enabledIds)
            {
                string? path = Resolve(id, dirs);
                if (path == null)
                {
                    Console.Error.WriteLine($"warning: plugin '{id}' not found under: {string.Join(", ", dirs)}");
                    continue;
                }
                try
                {
                    loaded.Add(Assembly.LoadFrom(path));
                }
                catch (Exception ex)
                {
                    Console.Error.WriteLine($"warning: failed to load plugin '{id}': {ex.Message}");
                }
            }
            return loaded;
        }

        /// <summary>ロード済みプラグインアセンブリから <see cref="IModule"/> を集める(DI 登録用)。</summary>
        public static IReadOnlyList<IModule> CollectModules(IEnumerable<Assembly> assemblies)
        {
            var modules = new List<IModule>();
            foreach (Assembly asm in assemblies)
            {
                foreach (Type t in SafeGetTypes(asm))
                {
                    if (typeof(IModule).IsAssignableFrom(t) && !t.IsAbstract
                        && t.GetConstructor(Type.EmptyTypes) != null
                        && Activator.CreateInstance(t) is IModule module)
                    {
                        modules.Add(module);
                    }
                }
            }
            return modules;
        }

        private static string? Resolve(string id, IEnumerable<string> searchDirs)
        {
            foreach (string dir in searchDirs)
            {
                string nested = Path.Combine(dir, id, id + ".dll");
                if (File.Exists(nested))
                {
                    return nested;
                }
                string flat = Path.Combine(dir, id + ".dll");
                if (File.Exists(flat))
                {
                    return flat;
                }
            }
            return null;
        }

        private static IEnumerable<Type> SafeGetTypes(Assembly asm)
        {
            try
            {
                return asm.GetTypes();
            }
            catch (ReflectionTypeLoadException ex)
            {
                var result = new List<Type>();
                foreach (Type? t in ex.Types)
                {
                    if (t != null)
                    {
                        result.Add(t);
                    }
                }
                return result;
            }
        }
    }
}
