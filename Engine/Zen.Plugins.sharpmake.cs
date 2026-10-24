using Sharpmake;
using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Text;
using System.Text.Json;
using System.Text.Json.Nodes;

namespace Zen
{
    /**
     * <summary>
     * プラグイン(Docs/Design/Plugins.md)の目録と解決。
     *
     *   Engine/Plugins/&lt;Name&gt;/&lt;Name&gt;.zplugin(定義 = 「私は何者か」)
     *     + プロジェクトの選択(.znproj の [Plugins] 表。無ければ定義の defaultEnabled)
     *     → 解決結果(<see cref="ResolvedPluginsPath"/> の JSON が正本)
     *     → ソリューション / Entry のリンク / 起動一覧の生成ヘッダ(将来は C# / cook / パッケージも同じ JSON を読む)
     *
     * モジュール間の依存は Sharpmake だけが持つ(.zplugin に書かない)。依存の検査は Zen.Architecture.sharpmake.cs。
     * </summary>
     */
    public static class PluginCatalog
    {
        public const int FormatVersion = 2;

        /** モジュールを読み込むホスト(プロセス / アプリケーション)。 */
        public enum ModuleTarget
        {
            Game,   // ランタイムのプロセス(Zen-Entry)。アプリにリンクし、起動時に ModuleManager::LoadModule する
            Editor, // エディタのプロセス(段階 2)
            Cook,   // cook ホスト(段階 5)
            Test,   // テスト exe。ソリューションに載せるだけ
        }

        public sealed class ModuleEntry
        {
            public string Name;
            public ModuleTarget Target;
            public Type ProjectType;
        }

        public sealed class PluginEntry
        {
            public string Name;
            public string Description;
            public string Directory;
            public bool DefaultEnabled;
            public List<Platform> Platforms = new();
            public List<ModuleEntry> Modules = new();

            // 解決結果
            public bool Enabled;
            public string EnabledBy; // "default" / "project"

            public bool SupportsPlatform(Platform platform) => Platforms.Contains(platform);
        }

        public static string PluginsDirectory => Path.Combine(Globals.RootDirectory, "Plugins");

        public static string GeneratedIncludeDirectory =>
            Path.Combine(Globals.IntermediateDirectory, "Generated", "Plugins");

        /** 解決結果の正本。ビルド・起動・(将来)cook / パッケージは全てこれ由来の選択を使う。 */
        public static string ResolvedPluginsPath =>
            Path.Combine(Globals.IntermediateDirectory, "Plugins", "ResolvedPlugins.json");

        private static List<PluginEntry> _plugins;
        private static string _projectFile;

        /**
         * 有効なモジュールが無効なプラグインを必要としている(Plugins.md §3)。生成はエラーで止めるが、
         * 解決結果にも書き出し、エディタがプロジェクトを開くときに「有効にする / 依存元を無効にする」を聞けるようにする。
         */
        public sealed class DisabledDependency
        {
            public string RequiredBy;       // 依存元のプラグイン名(本体のモジュールならモジュール名)
            public bool RequiredByPlugin;   // 依存元がプラグインか(本体なら「依存元を無効にする」は選べない)
            public string RequiredByModule;
            public string Plugin;           // 無効な依存先のプラグイン
            public string Module;
        }

        private static readonly List<DisabledDependency> _disabledDependencies = new();

        public static IReadOnlyList<DisabledDependency> DisabledDependencies => _disabledDependencies;

        /** 選択を書く場所(エラーメッセージ用)。 */
        public static string SelectionSource =>
            _projectFile != null ? $"{_projectFile} の [Plugins]" : "各 .zplugin の defaultEnabled(/project でプロジェクトを渡すと .znproj の [Plugins] で選べる)";

        public static void AddDisabledDependency(DisabledDependency dependency)
        {
            if (!_disabledDependencies.Any(existing => existing.RequiredByModule == dependency.RequiredByModule && existing.Module == dependency.Module))
            {
                _disabledDependencies.Add(dependency);
                WriteResolvedPlugins();
            }
        }

        public static IReadOnlyList<PluginEntry> Plugins =>
            _plugins ?? throw new Error("PluginCatalog.Initialize より前に目録を参照しました。");

        public static IEnumerable<PluginEntry> Enabled => Plugins.Where(plugin => plugin.Enabled);

        /**
         * 生成の最初に 1 回呼ぶ: 定義を読み、プロジェクトの選択で解決し、正本の JSON と生成ヘッダを書く。
         * projectFile = /project('…znproj')。null なら各プラグインの defaultEnabled。
         */
        public static void Initialize(string projectFile)
        {
            _projectFile = string.IsNullOrEmpty(projectFile) ? null : Util.SimplifyPath(Path.GetFullPath(projectFile));
            _plugins = Load();
            _disabledDependencies.Clear();
            Resolve(ReadProjectSelection(_projectFile));
            WriteResolvedPlugins();
            WriteEnabledModulesHeader();
        }

        /** 有効なプラグインのうち target のプラットフォームに対応するものの全モジュールをソリューションへ載せる。 */
        public static void AddToSolution(Solution.Configuration conf, CommonTarget target)
        {
            foreach (ModuleEntry module in EnabledModules(target.Platform, module => module.ProjectType != null))
            {
                conf.AddProject(module.ProjectType, target);
            }
        }

        /**
         * アプリ(合成ルート)用: 有効な Game モジュールへ依存し、生成ヘッダ(ZenEnabledPlugins.generated.h)の
         * include パスを通す。起動側はヘッダの一覧を LoadModule する(手書きで名前を並べない)。
         */
        public static void LinkEnabledGameModules(Project.Configuration conf, CommonTarget target)
        {
            conf.IncludePaths.Add(GeneratedIncludeDirectory);
            foreach (ModuleEntry module in EnabledModules(target.Platform, module => module.Target == ModuleTarget.Game))
            {
                conf.AddPrivateDependency(target, module.ProjectType);
            }
        }

        /** プロジェクトの .sharpmake.cs が置かれたプラグイン(旧来の Sources/ などなら null)。 */
        public static PluginEntry FindOwner(Project project)
        {
            string path = Util.SimplifyPath(project.SharpmakeCsPath);
            return Plugins.FirstOrDefault(plugin =>
                path.StartsWith(plugin.Directory + Path.DirectorySeparatorChar, StringComparison.OrdinalIgnoreCase));
        }

        /** プラグインのモジュールなら .zplugin の宣言(旧来のモジュールなら null)。 */
        public static ModuleEntry FindModule(Project project)
        {
            return FindOwner(project)?.Modules.FirstOrDefault(module => module.ProjectType == project.GetType());
        }

        private static IEnumerable<ModuleEntry> EnabledModules(Platform platform, Func<ModuleEntry, bool> filter)
        {
            return Enabled
                .Where(plugin => plugin.SupportsPlatform(platform))
                .SelectMany(plugin => plugin.Modules)
                .Where(filter);
        }

        private static List<PluginEntry> Load()
        {
            var plugins = new List<PluginEntry>();
            if (!Directory.Exists(PluginsDirectory))
            {
                return plugins;
            }

            foreach (string directory in Directory.GetDirectories(PluginsDirectory).OrderBy(d => d, StringComparer.Ordinal))
            {
                string folderName = Path.GetFileName(directory);
                string manifestPath = Path.Combine(directory, folderName + ".zplugin");
                if (!File.Exists(manifestPath))
                {
                    throw new Error($"プラグインのフォルダ {directory} に {folderName}.zplugin がありません(フォルダ名 = プラグイン名)。");
                }
                plugins.Add(Parse(manifestPath, Util.SimplifyPath(directory), folderName));
            }
            return plugins;
        }

        private static readonly string[] ManifestKeys = { "formatVersion", "name", "description", "defaultEnabled", "platforms", "modules" };
        private static readonly string[] ModuleKeys = { "name", "target" };

        private static PluginEntry Parse(string manifestPath, string directory, string folderName)
        {
            string Fail(string message) => throw new Error($"{manifestPath}: {message}");

            JsonObject root;
            try
            {
                root = JsonNode.Parse(File.ReadAllText(manifestPath)) as JsonObject;
            }
            catch (Exception exception)
            {
                throw new Error($"{manifestPath}: JSON として読めません: {exception.Message}");
            }
            if (root == null)
            {
                Fail("最上位が JSON オブジェクトではありません。");
            }
            // 知らないキーは落とす(書き間違いの黙殺と、モジュール依存・レイヤー等の「第 2 のビルドシステム」化を防ぐ)。
            foreach (KeyValuePair<string, JsonNode> pair in root)
            {
                if (!ManifestKeys.Contains(pair.Key))
                {
                    Fail($"未知のキー {pair.Key}(使えるのは {string.Join(" / ", ManifestKeys)}。モジュール間の依存は .sharpmake.cs に書く)。");
                }
            }

            int formatVersion = root["formatVersion"]?.GetValue<int>() ?? 0;
            if (formatVersion != FormatVersion)
            {
                Fail($"formatVersion は {FormatVersion} であること(実際 {formatVersion})。");
            }

            var plugin = new PluginEntry
            {
                Name = root["name"]?.GetValue<string>() ?? Fail("name がありません。"),
                Description = root["description"]?.GetValue<string>() ?? string.Empty,
                Directory = directory,
                DefaultEnabled = root["defaultEnabled"]?.GetValue<bool>() ?? false,
            };
            if (plugin.Name != folderName)
            {
                Fail($"name({plugin.Name})はフォルダ名({folderName})と一致すること。");
            }

            foreach (JsonNode node in root["platforms"]?.AsArray() ?? new JsonArray())
            {
                string name = node.GetValue<string>();
                if (!Enum.TryParse(name, ignoreCase: false, out Platform platform))
                {
                    Fail($"未知のプラットフォーム {name}(Sharpmake の Platform 名: win64 / linux 等)。");
                }
                plugin.Platforms.Add(platform);
            }
            if (plugin.Platforms.Count == 0)
            {
                Fail("platforms が空です。");
            }

            if (root["modules"] is not JsonArray modules || modules.Count == 0)
            {
                Fail("modules がありません。");
                return plugin;
            }
            foreach (JsonNode node in modules)
            {
                if (node is not JsonObject module)
                {
                    Fail("modules[] はオブジェクトであること。");
                    return plugin;
                }
                foreach (KeyValuePair<string, JsonNode> pair in module)
                {
                    if (!ModuleKeys.Contains(pair.Key))
                    {
                        Fail($"modules[] の未知のキー {pair.Key}(使えるのは {string.Join(" / ", ModuleKeys)})。");
                    }
                }
                string name = module["name"]?.GetValue<string>() ?? Fail("modules[].name がありません。");
                string targetText = module["target"]?.GetValue<string>() ?? Fail($"モジュール {name} の target がありません。");
                if (!Enum.TryParse(targetText, ignoreCase: false, out ModuleTarget target))
                {
                    Fail($"モジュール {name} の target {targetText} は未知(Game / Editor / Cook / Test)。");
                }
                if (target == ModuleTarget.Cook)
                {
                    Fail($"モジュール {name}: target {targetText} はまだ読み込みの仕組みが無い(Plugins.md §8 の段階 5)。");
                }
                if (target == ModuleTarget.Editor)
                {
                    // エディタのモジュールは C#(.csproj)。エディタのソリューションがビルドし、エディタが解決結果を見て読む。
                    // 規約: Editor/<X>/<X>.csproj → Binaries/Editor/<X>.dll(Sharpmake のプロジェクトではない)。
                    string csproj = Path.Combine(directory, "Editor", name, name + ".csproj");
                    if (!File.Exists(csproj))
                    {
                        Fail($"Editor モジュール {name} の {csproj} がありません。");
                    }
                    plugin.Modules.Add(new ModuleEntry { Name = name, Target = target, ProjectType = null });
                    continue;
                }
                // 規約: モジュール名 X ⇔ Sharpmake のプロジェクト型 Zen.XProject(.sharpmake.cs はプラグインのフォルダ配下)。
                Type projectType = typeof(CommonProject).Assembly.GetType("Zen." + name + "Project");
                if (projectType == null)
                {
                    Fail($"モジュール {name} のプロジェクト型 Zen.{name}Project が見つかりません"
                        + "(.sharpmake.cs を Plugins/<Name>/<Native|Tests>/<Module>/ に置く)。");
                }
                plugin.Modules.Add(new ModuleEntry { Name = name, Target = target, ProjectType = projectType });
            }
            return plugin;
        }

        /**
         * .znproj(TOML)の [Plugins] 表 = プロジェクトの選択(`XeSS = true` / `DLSS = false`)。
         * Sharpmake には TOML の読み手が無いので、この表の「名前 = true/false」だけを読む(他の表・キーは無視)。
         */
        private static Dictionary<string, bool> ReadProjectSelection(string projectFile)
        {
            var selection = new Dictionary<string, bool>(StringComparer.Ordinal);
            if (projectFile == null)
            {
                return selection;
            }
            if (!File.Exists(projectFile))
            {
                throw new Error($"/project に渡した {projectFile} がありません。");
            }

            bool inPlugins = false;
            int lineNumber = 0;
            foreach (string rawLine in File.ReadAllLines(projectFile))
            {
                ++lineNumber;
                int comment = rawLine.IndexOf('#');
                string line = (comment >= 0 ? rawLine.Substring(0, comment) : rawLine).Trim();
                if (line.Length == 0)
                {
                    continue;
                }
                if (line.StartsWith("["))
                {
                    inPlugins = line == "[Plugins]";
                    continue;
                }
                if (!inPlugins)
                {
                    continue;
                }
                string[] parts = line.Split('=', 2);
                string name = parts[0].Trim().Trim('"');
                string value = parts.Length == 2 ? parts[1].Trim() : string.Empty;
                if (value != "true" && value != "false")
                {
                    throw new Error($"{projectFile}({lineNumber}): [Plugins] の値は true / false のみ(実際 '{line}')。");
                }
                selection[name] = value == "true";
            }
            return selection;
        }

        private static void Resolve(Dictionary<string, bool> selection)
        {
            foreach (string name in selection.Keys)
            {
                if (!Plugins.Any(plugin => plugin.Name == name))
                {
                    throw new Error($"{_projectFile}: [Plugins] の {name} というプラグインはありません"
                        + $"(あるのは {string.Join(" / ", Plugins.Select(plugin => plugin.Name))})。");
                }
            }
            foreach (PluginEntry plugin in Plugins)
            {
                if (selection.TryGetValue(plugin.Name, out bool enabled))
                {
                    plugin.Enabled = enabled;
                    plugin.EnabledBy = "project";
                }
                else
                {
                    plugin.Enabled = plugin.DefaultEnabled;
                    plugin.EnabledBy = "default";
                }
            }
        }

        private static void WriteResolvedPlugins()
        {
            var plugins = new JsonArray();
            foreach (PluginEntry plugin in Plugins)
            {
                var modules = new JsonArray();
                foreach (ModuleEntry module in plugin.Modules)
                {
                    modules.Add(new JsonObject { ["name"] = module.Name, ["target"] = module.Target.ToString() });
                }
                var platforms = new JsonArray();
                foreach (Platform platform in plugin.Platforms)
                {
                    platforms.Add(platform.ToString());
                }
                plugins.Add(new JsonObject
                {
                    ["name"] = plugin.Name,
                    ["enabled"] = plugin.Enabled,
                    ["enabledBy"] = plugin.EnabledBy,
                    ["defaultEnabled"] = plugin.DefaultEnabled, // エディタが .znproj の選択と比べる(ビルドと選択の食い違いの検出)
                    ["directory"] = Path.GetRelativePath(Globals.RootDirectory, plugin.Directory).Replace('\\', '/'),
                    ["platforms"] = platforms,
                    ["modules"] = modules,
                });
            }
            var root = new JsonObject
            {
                ["formatVersion"] = 1,
                ["project"] = _projectFile == null ? null : _projectFile.Replace('\\', '/'),
                ["plugins"] = plugins,
                ["disabledDependencies"] = new JsonArray(_disabledDependencies.Select(dependency => (JsonNode)new JsonObject
                {
                    ["requiredBy"] = dependency.RequiredBy,
                    ["requiredByModule"] = dependency.RequiredByModule,
                    ["requiredByPlugin"] = dependency.RequiredByPlugin,
                    ["plugin"] = dependency.Plugin,
                    ["module"] = dependency.Module,
                }).ToArray()),
            };
            // JsonSerializerOptions は Sharpmake の実行環境で TypeInfoResolver を要求して落ちるので、writer で直接書く。
            using var stream = new MemoryStream();
            using (var writer = new Utf8JsonWriter(stream, new JsonWriterOptions { Indented = true }))
            {
                root.WriteTo(writer);
            }
            WriteIfChanged(ResolvedPluginsPath, Encoding.UTF8.GetString(stream.ToArray()) + "\n");
        }

        // 起動時に読む Game モジュールの一覧(プラットフォームごと)。解決結果から作る。
        private static void WriteEnabledModulesHeader()
        {
            var platformMacros = new (Platform Platform, string Macro)[]
            {
                (Platform.win64, "ZEN_PLATFORM_WINDOWS"),
                (Platform.linux, "ZEN_PLATFORM_LINUX"),
                (Platform.mac, "ZEN_PLATFORM_MAC"),
            };

            var text = new StringBuilder();
            text.Append("// 生成物(Engine/Zen.Plugins.sharpmake.cs)。編集しない。元 = Engine/Intermediate/Plugins/ResolvedPlugins.json。\n");
            text.Append("#pragma once\n\n#include <array>\n\n");
            text.Append("namespace zen::generated\n{\n");
            text.Append("\tstruct EnabledPluginModule final\n\t{\n\t\tconst char8_t* plugin;\n\t\tconst char8_t* module;\n\t};\n\n");
            for (int i = 0; i < platformMacros.Length; ++i)
            {
                (Platform platform, string macro) = platformMacros[i];
                List<(string Plugin, string Module)> modules = Enabled
                    .Where(plugin => plugin.SupportsPlatform(platform))
                    .SelectMany(plugin => plugin.Modules
                        .Where(module => module.Target == ModuleTarget.Game)
                        .Select(module => (plugin.Name, module.Name)))
                    .ToList();

                text.Append(i == 0 ? "#if " : "#elif ").Append(macro).Append('\n');
                AppendModuleArray(text, modules);
            }
            text.Append("#else\n");
            AppendModuleArray(text, new List<(string, string)>());
            text.Append("#endif\n}\n");

            WriteIfChanged(Path.Combine(GeneratedIncludeDirectory, "ZenEnabledPlugins.generated.h"), text.ToString());
        }

        private static void AppendModuleArray(StringBuilder text, List<(string Plugin, string Module)> modules)
        {
            text.Append($"\tinline constexpr std::array<EnabledPluginModule, {modules.Count}> kEnabledGamePluginModules{{ {{\n");
            foreach ((string plugin, string module) in modules)
            {
                text.Append($"\t\tEnabledPluginModule{{ u8\"{plugin}\", u8\"{module}\" }},\n");
            }
            text.Append("\t} };\n");
        }

        // 内容が同じなら書かない(生成ヘッダの時刻が進んで再ビルドが走るのを避ける)。
        private static void WriteIfChanged(string path, string content)
        {
            Directory.CreateDirectory(Path.GetDirectoryName(path));
            if (!File.Exists(path) || File.ReadAllText(path) != content)
            {
                File.WriteAllText(path, content, new UTF8Encoding(false));
            }
        }
    }
}
