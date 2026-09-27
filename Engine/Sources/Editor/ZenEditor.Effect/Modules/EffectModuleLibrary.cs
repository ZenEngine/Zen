using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using ZenEditor.Effect.Compile;

namespace ZenEditor.Effect.Modules
{
    /// <summary>
    /// モジュールの一覧(id → ソース)。エンジン標準(Engine/Content/Effects/Modules)と追加のルートを走査する。
    /// スタックはモジュールを id で参照する(ファイルの場所・名前を変えても壊れない)。
    /// </summary>
    public sealed class EffectModuleLibrary
    {
        public const string EngineModulesRelative = "Engine/Content/Effects/Modules";

        private readonly Dictionary<string, EffectModuleSource> _byId = new(StringComparer.Ordinal);
        private readonly List<EffectDiagnostic> _diagnostics = new();

        public IReadOnlyCollection<EffectModuleSource> Modules => _byId.Values;

        /// <summary>読み込み時の診断(書式エラー・id の重複)。</summary>
        public IReadOnlyList<EffectDiagnostic> Diagnostics => _diagnostics;

        public bool TryGet(string id, out EffectModuleSource module) => _byId.TryGetValue(id, out module!);

        /// <summary>エンジン標準のモジュール + <paramref name="extraRoots"/> を読む。</summary>
        public static EffectModuleLibrary Load(IEnumerable<string>? extraRoots = null)
        {
            var library = new EffectModuleLibrary();
            string? engine = FindEngineModulesDirectory();
            if (engine != null)
            {
                library.AddDirectory(engine);
            }
            else
            {
                library._diagnostics.Add(EffectDiagnostic.Warning($"{EngineModulesRelative} が見つかりません(標準モジュール無し)。"));
            }
            foreach (string root in extraRoots ?? Array.Empty<string>())
            {
                library.AddDirectory(root);
            }
            return library;
        }

        public void AddDirectory(string directory)
        {
            if (!Directory.Exists(directory))
            {
                return;
            }
            foreach (string file in Directory.EnumerateFiles(directory, "*.slang", SearchOption.AllDirectories)
                         .OrderBy(f => f, StringComparer.OrdinalIgnoreCase))
            {
                AddFile(file);
            }
        }

        public EffectModuleSource? AddFile(string file)
        {
            EffectModuleSource? module = EffectModuleParser.ParseFile(Path.GetFullPath(file), _diagnostics);
            return module != null ? Add(module) : null;
        }

        /// <summary>メモリ上のソースを足す(テスト・エディタの未保存バッファ用)。</summary>
        public EffectModuleSource? AddSource(string text, string virtualPath)
        {
            EffectModuleSource? module = EffectModuleParser.Parse(text, virtualPath, _diagnostics);
            return module != null ? Add(module) : null;
        }

        private EffectModuleSource? Add(EffectModuleSource module)
        {
            if (_byId.TryGetValue(module.Id, out EffectModuleSource? existing))
            {
                _diagnostics.Add(EffectDiagnostic.Error(
                    $"モジュール id '{module.Id}' が重複しています(先に読んだ {existing.FilePath} を使います)。",
                    file: module.FilePath));
                return null;
            }
            _byId.Add(module.Id, module);
            return module;
        }

        /// <summary>
        /// 画面に出すモジュールのファイル名。エンジンのあるフォルダ(Engine の親)の下なら相対(<c>Engine/Content/Effects/Modules/…</c>)、
        /// それ以外はファイル名だけ(フルパスは長く、置き場所の違う人の間で意味が無い)。
        /// </summary>
        public static string DisplayPath(string file)
        {
            string? modules = FindEngineModulesDirectory();
            string? root = modules != null ? Directory.GetParent(modules)?.Parent?.Parent?.Parent?.FullName : null;
            if (root != null)
            {
                string relative = Path.GetRelativePath(root, file);
                if (!relative.StartsWith("..", StringComparison.Ordinal) && !Path.IsPathRooted(relative))
                {
                    return relative.Replace('\\', '/');
                }
            }
            return Path.GetFileName(file);
        }

        public static string? FindEngineModulesDirectory()
        {
            foreach (string start in new[] { AppContext.BaseDirectory, Directory.GetCurrentDirectory() })
            {
                for (DirectoryInfo? dir = new(start); dir != null; dir = dir.Parent)
                {
                    string candidate = Path.Combine(dir.FullName, "Engine", "Content", "Effects", "Modules");
                    if (Directory.Exists(candidate))
                    {
                        return candidate;
                    }
                    candidate = Path.Combine(dir.FullName, "Content", "Effects", "Modules");
                    if (Directory.Exists(candidate) && File.Exists(Path.Combine(dir.FullName, "Shaders", "Shaders.toml")))
                    {
                        return candidate;
                    }
                }
            }
            return null;
        }
    }
}
