using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Reflection;
using System.Runtime.Loader;

namespace ZenEditor.Core.Modules
{
    /// <summary>
    /// モジュールの**自己登録発見**(UE の IMPLEMENT_MODULE + descriptor Type 相当の C# 版)。
    /// <c>AppContext.BaseDirectory</c> の <c>ZenEditor.*.dll</c> を走査し、<see cref="ModuleAttribute"/> を持つ
    /// <see cref="IModule"/> のうち <see cref="ModuleAttribute.Kind"/> が指定 kind に含まれるものを返す。
    ///
    /// <para>
    /// 編集者(App・JIT)は <c>Discover(Runtime, Editor)</c>、ヘッドレス CLI(<c>zen</c>・JIT)は
    /// <c>Discover(Runtime)</c> を呼ぶ —— **どちらも同じ自己登録**(中央の手書きリスト無)。物理的な依存閉包でも
    /// 絞られる(CLI の出力に UI モジュール DLL は無い)が、kind で意図を明示し二重の保険にする。
    /// データ層(<see cref="DataModules"/>)は属性を持たず対象外(明示登録=AOT 共有)。
    /// AOT の <c>zen-cook</c> は反射走査せず source-gen 側で同 kind を集める想定(この API は JIT ホスト専用)。
    /// </para>
    ///
    /// 発見順は型 FullName で決定的にソートする。
    /// </summary>
    public static class ModuleDiscovery
    {
        public static IReadOnlyList<IModule> Discover(params ModuleKind[] kinds)
        {
            var wanted = new HashSet<ModuleKind>(kinds);

            // 参照しているが未使用でまだロードされていない機能アセンブリを確実に載せる。
            foreach (string dll in Directory.EnumerateFiles(AppContext.BaseDirectory, "ZenEditor.*.dll"))
            {
                try
                {
                    AssemblyLoadContext.Default.LoadFromAssemblyPath(dll);
                }
                catch (Exception ex)
                {
                    Debug.WriteLine($"[ModuleDiscovery] load '{dll}' failed: {ex.Message}");
                }
            }

            var found = new List<(string Name, IModule Module)>();
            foreach (Assembly assembly in AssemblyLoadContext.Default.Assemblies)
            {
                if (assembly.GetName().Name is not { } name
                    || !name.StartsWith("ZenEditor.", StringComparison.Ordinal))
                {
                    continue;
                }

                Type[] types;
                try
                {
                    types = assembly.GetTypes();
                }
                catch (ReflectionTypeLoadException ex)
                {
                    types = ex.Types.Where(t => t != null).ToArray()!;
                }
                catch
                {
                    continue;
                }

                foreach (Type type in types)
                {
                    if (type is { IsClass: true, IsAbstract: false }
                        && typeof(IModule).IsAssignableFrom(type)
                        && type.GetCustomAttribute<ModuleAttribute>() is { } attribute
                        && wanted.Contains(attribute.Kind)
                        && Activator.CreateInstance(type) is IModule module)
                    {
                        found.Add((type.FullName ?? type.Name, module));
                    }
                }
            }

            return found
                .OrderBy(m => m.Name, StringComparer.Ordinal)
                .Select(m => m.Module)
                .ToList();
        }
    }
}
