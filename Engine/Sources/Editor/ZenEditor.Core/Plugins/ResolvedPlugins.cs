using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Text.Json;

namespace ZenEditor.Core.Plugins
{
    /// <summary>プラグインのモジュールを読み込むホスト(<c>.zplugin</c> の <c>target</c>)。</summary>
    public enum PluginModuleTarget
    {
        Game,
        Editor,
        Cook,
        Test,
    }

    public sealed record ResolvedPluginModule(string Name, PluginModuleTarget Target);

    public sealed record ResolvedPlugin(
        string Name,
        bool Enabled,
        bool DefaultEnabled,
        string Directory,
        IReadOnlyList<ResolvedPluginModule> Modules);

    /// <summary>有効なモジュールが無効なプラグインを必要としている(ビルドの生成はこれで止まっている)。</summary>
    /// <param name="RequiredByPlugin">依存元がプラグインか(本体のモジュールなら「依存元を無効にする」は選べない)。</param>
    public sealed record DisabledPluginDependency(
        string RequiredBy, string RequiredByModule, bool RequiredByPlugin, string Plugin, string Module);

    /// <summary>
    /// ビルドが書いたプラグインの解決結果(<c>Engine/Intermediate/Plugins/ResolvedPlugins.json</c>)。これが正本で、
    /// エディタは有効なプラグインの Editor モジュールをこれに従って読む(Docs/Design/Plugins.md §3)。
    /// </summary>
    public sealed class ResolvedPlugins
    {
        public const string RelativePath = "Intermediate/Plugins/ResolvedPlugins.json";

        public required string EngineRoot { get; init; }

        /// <summary>生成に渡されたプロジェクト(<c>/project</c>)。null = 各プラグインの既定値で生成した。</summary>
        public string? Project { get; init; }

        public required IReadOnlyList<ResolvedPlugin> Plugins { get; init; }

        public required IReadOnlyList<DisabledPluginDependency> DisabledDependencies { get; init; }

        /// <summary>エンジンのルート(<c>Engine/</c>)から読む。無ければ false(まだ一度も生成していない)。</summary>
        public static bool TryLoad(string engineRoot, out ResolvedPlugins? resolved, out string? error)
        {
            resolved = null;
            error = null;
            string path = Path.Combine(engineRoot, RelativePath);
            if (!File.Exists(path))
            {
                error = $"{path} がありません(プロジェクトファイルの生成がまだ)。";
                return false;
            }
            try
            {
                resolved = Parse(engineRoot, File.ReadAllText(path));
                return true;
            }
            catch (Exception ex) when (ex is JsonException or InvalidDataException or KeyNotFoundException or InvalidOperationException)
            {
                error = $"{path} を読めません: {ex.Message}";
                return false;
            }
        }

        public static ResolvedPlugins Parse(string engineRoot, string json)
        {
            using JsonDocument document = JsonDocument.Parse(json);
            JsonElement root = document.RootElement;
            if (root.GetProperty("formatVersion").GetInt32() != 1)
            {
                throw new InvalidDataException("ResolvedPlugins.json の formatVersion が 1 ではありません。");
            }

            var plugins = new List<ResolvedPlugin>();
            foreach (JsonElement plugin in root.GetProperty("plugins").EnumerateArray())
            {
                var modules = new List<ResolvedPluginModule>();
                foreach (JsonElement module in plugin.GetProperty("modules").EnumerateArray())
                {
                    modules.Add(new ResolvedPluginModule(
                        module.GetProperty("name").GetString()!,
                        Enum.Parse<PluginModuleTarget>(module.GetProperty("target").GetString()!)));
                }
                plugins.Add(new ResolvedPlugin(
                    plugin.GetProperty("name").GetString()!,
                    plugin.GetProperty("enabled").GetBoolean(),
                    plugin.TryGetProperty("defaultEnabled", out JsonElement defaultEnabled) && defaultEnabled.GetBoolean(),
                    plugin.GetProperty("directory").GetString()!,
                    modules));
            }

            var disabled = new List<DisabledPluginDependency>();
            if (root.TryGetProperty("disabledDependencies", out JsonElement dependencies))
            {
                foreach (JsonElement dependency in dependencies.EnumerateArray())
                {
                    disabled.Add(new DisabledPluginDependency(
                        dependency.GetProperty("requiredBy").GetString()!,
                        dependency.GetProperty("requiredByModule").GetString()!,
                        dependency.GetProperty("requiredByPlugin").GetBoolean(),
                        dependency.GetProperty("plugin").GetString()!,
                        dependency.GetProperty("module").GetString()!));
                }
            }

            return new ResolvedPlugins
            {
                EngineRoot = engineRoot,
                Project = root.TryGetProperty("project", out JsonElement project) && project.ValueKind == JsonValueKind.String
                    ? project.GetString()
                    : null,
                Plugins = plugins,
                DisabledDependencies = disabled,
            };
        }

        /// <summary>有効なプラグインの Editor モジュールの DLL(規約: <c>&lt;Plugin&gt;/Binaries/Editor/&lt;Module&gt;.dll</c>)。</summary>
        public IEnumerable<(ResolvedPlugin Plugin, string Module, string DllPath)> EnabledEditorModules()
        {
            foreach (ResolvedPlugin plugin in Plugins.Where(static plugin => plugin.Enabled))
            {
                foreach (ResolvedPluginModule module in plugin.Modules.Where(static module => module.Target == PluginModuleTarget.Editor))
                {
                    string dll = Path.Combine(EngineRoot, plugin.Directory, "Binaries", "Editor", module.Name + ".dll");
                    yield return (plugin, module.Name, Path.GetFullPath(dll));
                }
            }
        }

        /// <summary>
        /// プロジェクトの選択(<see cref="ZenProject.Plugins"/>)と、ビルドが使った解決結果を比べる。
        /// </summary>
        public PluginSelectionReport CompareWith(IReadOnlyDictionary<string, bool> selection)
        {
            var unknown = selection.Keys.Where(name => !Plugins.Any(plugin => plugin.Name == name)).OrderBy(static n => n, StringComparer.Ordinal).ToList();
            var mismatches = new List<PluginSelectionMismatch>();
            foreach (ResolvedPlugin plugin in Plugins)
            {
                bool wanted = selection.TryGetValue(plugin.Name, out bool selected) ? selected : plugin.DefaultEnabled;
                if (wanted != plugin.Enabled)
                {
                    mismatches.Add(new PluginSelectionMismatch(plugin.Name, wanted, plugin.Enabled));
                }
            }
            return new PluginSelectionReport(unknown, mismatches, mismatches.Count == 0 ? DisabledDependencies : Array.Empty<DisabledPluginDependency>());
        }
    }

    /// <summary>プロジェクトが望む状態(<paramref name="Wanted"/>)とビルドの状態(<paramref name="Built"/>)が違うプラグイン。</summary>
    public sealed record PluginSelectionMismatch(string Plugin, bool Wanted, bool Built);

    /// <summary>
    /// 照合の結果。<see cref="Mismatches"/> があるときは解決結果が別の選択のものなので、<see cref="DisabledDependencies"/> は
    /// 空にする(古い結果の依存関係で聞かない。まず今の選択で生成し直す)。
    /// </summary>
    public sealed record PluginSelectionReport(
        IReadOnlyList<string> UnknownPlugins,
        IReadOnlyList<PluginSelectionMismatch> Mismatches,
        IReadOnlyList<DisabledPluginDependency> DisabledDependencies)
    {
        public bool IsConsistent => UnknownPlugins.Count == 0 && Mismatches.Count == 0 && DisabledDependencies.Count == 0;

        /// <summary>人が読む説明(CLI の警告・エディタの一覧で共通)。直し方まで書く。</summary>
        public IEnumerable<string> Describe()
        {
            foreach (string name in UnknownPlugins)
            {
                yield return $"[Plugins] の {name} というプラグインはありません。";
            }
            foreach (PluginSelectionMismatch mismatch in Mismatches)
            {
                yield return $"{mismatch.Plugin}: プロジェクトの選択は{OnOff(mismatch.Wanted)}ですが、今のビルドは{OnOff(mismatch.Built)}です"
                    + "(このプロジェクトでプロジェクトファイルを生成し直してビルドが必要)。";
            }
            foreach (DisabledPluginDependency dependency in DisabledDependencies)
            {
                string alternative = dependency.RequiredByPlugin ? $"、または {dependency.RequiredBy} = false にする" : "、または依存を外す";
                yield return $"{dependency.RequiredByModule}({dependency.RequiredBy})は無効なプラグイン {dependency.Plugin} を必要としています"
                    + $"([Plugins] に {dependency.Plugin} = true と書く{alternative})。";
            }
        }

        private static string OnOff(bool enabled) => enabled ? "有効" : "無効";
    }
}
