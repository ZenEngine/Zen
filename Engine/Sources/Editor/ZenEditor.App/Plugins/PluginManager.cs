using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Reflection;
using System.Runtime.Loader;
using Microsoft.Extensions.DependencyInjection;
using ZenEditor.Extensibility;

namespace ZenEditor.App.Plugins
{
    /// <summary>
    /// 組込みプラグインと <c>Plugins/</c> フォルダの DLL をロードし、
    /// DI 構築前(RegisterServices)・構築後(Initialize)の二段で初期化する。
    /// </summary>
    internal sealed class PluginManager
    {
        private readonly List<IEditorPlugin> _plugins = new();

        public IReadOnlyList<IEditorPlugin> Plugins => _plugins;

        public void Discover(IEnumerable<IEditorPlugin> builtIn, string pluginsDir)
        {
            _plugins.AddRange(builtIn);

            if (!Directory.Exists(pluginsDir))
            {
                return;
            }

            foreach (string dll in Directory.EnumerateFiles(pluginsDir, "*.dll"))
            {
                try
                {
                    // Default コンテキストへロードし、Extensibility 等の型同一性を本体と共有する。
                    Assembly assembly = AssemblyLoadContext.Default.LoadFromAssemblyPath(Path.GetFullPath(dll));

                    foreach (Type type in assembly.GetTypes())
                    {
                        if (typeof(IEditorPlugin).IsAssignableFrom(type) && !type.IsAbstract && type.IsClass)
                        {
                            if (Activator.CreateInstance(type) is IEditorPlugin plugin)
                            {
                                _plugins.Add(plugin);
                            }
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
            foreach (IEditorPlugin plugin in _plugins)
            {
                try { plugin.RegisterServices(services); }
                catch (Exception ex) { Debug.WriteLine($"[PluginManager] RegisterServices '{plugin.Name}' failed: {ex.Message}"); }
            }
        }

        public void InitializeAll(IEditorHost host)
        {
            foreach (IEditorPlugin plugin in _plugins)
            {
                try { plugin.Initialize(host); }
                catch (Exception ex) { Debug.WriteLine($"[PluginManager] Initialize '{plugin.Name}' failed: {ex.Message}"); }
            }
        }
    }
}
