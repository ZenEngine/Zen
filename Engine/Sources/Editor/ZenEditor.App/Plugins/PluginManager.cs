using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Reflection;
using System.Runtime.Loader;
using Microsoft.Extensions.DependencyInjection;
using ZenEditor.Core.Modules;

namespace ZenEditor.App.Plugins
{
    /// <summary>
    /// <c>Plugins/</c> フォルダの DLL から外部モジュール(<see cref="IModule"/>)を探索し、
    /// DI 構築前に隔離付きで RegisterServices する。本体モジュールは <c>ServiceConfig</c> 側が登録する。
    /// </summary>
    internal sealed class PluginManager
    {
        private readonly List<IModule> _modules = new();

        public IReadOnlyList<IModule> Modules => _modules;

        public void Discover(string pluginsDir)
        {
            if (!Directory.Exists(pluginsDir))
            {
                return;
            }

            // 既にロード済み(本体・フレームワーク)の DLL がプラグインフォルダにコピーされていても、
            // それらの IModule(CoreModule 等)を二重登録しないよう、新規ロードのアセンブリだけ対象にする。
            var preloaded = new HashSet<Assembly>(AssemblyLoadContext.Default.Assemblies);

            foreach (string dll in Directory.EnumerateFiles(pluginsDir, "*.dll"))
            {
                try
                {
                    // Default コンテキストへロードし、Extensibility 等の型同一性を本体と共有する。
                    Assembly assembly = AssemblyLoadContext.Default.LoadFromAssemblyPath(Path.GetFullPath(dll));
                    if (preloaded.Contains(assembly))
                    {
                        continue; // 依存でコピーされた本体/フレームワーク DLL は対象外。
                    }

                    foreach (Type type in assembly.GetTypes())
                    {
                        if (typeof(IModule).IsAssignableFrom(type) && !type.IsAbstract && type.IsClass
                            && Activator.CreateInstance(type) is IModule module)
                        {
                            _modules.Add(module);
                        }
                    }
                }
                catch (Exception ex)
                {
                    Debug.WriteLine($"[PluginManager] Failed to load '{dll}': {ex.Message}");
                }
            }
        }

        public void RegisterAll(IServiceCollection services)
        {
            // 外部コードは隔離(throw しても他プラグイン/本体を巻き込まない)。
            foreach (IModule module in _modules)
            {
                try { module.RegisterServices(services); }
                catch (Exception ex) { Debug.WriteLine($"[PluginManager] RegisterServices '{module.Name}' failed: {ex.Message}"); }
            }
        }
    }
}
