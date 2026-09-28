using Sharpmake;
using System;
using System.Collections.Generic;
using System.Linq;

namespace Zen
{
    /**
     * <summary>
     * モジュールの役割(Docs/Design/Plugins.md §4)。依存してよい先を決める一般ルールの単位。
     * 各モジュールの .sharpmake.cs が <see cref="CommonProject.Role"/> で宣言する(既定は Game = 最も厳しい)。
     * </summary>
     */
    public enum ModuleRole
    {
        Game,        // 出荷ランタイムのサブシステム(Core・Engine・Renderer・Physics …)
        Integration, // 複数のサブシステムを結ぶ(RenderIntegration・PhysicsIntegration・Camera・Scripting・Ui …)
        Editor,      // エディタ専用(ランタイムのプロセスに載るエディタ連携も含む)
        Cook,        // cook 専用(資産の変換・生成)
        Tool,        // ツール(cook ホスト・コンバータ・シェーダービルド等)
        App,         // アプリの合成ルート(Entry)
        Test,        // テスト
        External,    // Thirdparty(検査しない)
    }

    /**
     * <summary>
     * モジュール依存の検査(Plugins.md §4)。Sharpmake の依存宣言が正本で、ここは読むだけ。
     *
     *   一般ルール   : 役割ごとの「依存してよい先」(<see cref="AllowedTargets"/>)+ プラグインの規則
     *   Zen 固有ルール: 経路ごと禁止する組(<see cref="ForbiddenPaths"/>)。直接でなく推移的に見る
     *   既知の違反   : 調査中の違反(<see cref="KnownViolations"/>)。減らす方向にしか動かさない
     *
     * 違反は生成エラー。EventPostSolutionLink から全ソリューション構成について呼ぶ。
     * </summary>
     */
    public static class ArchitectureValidator
    {
        private static readonly Dictionary<ModuleRole, ModuleRole[]> AllowedTargets = new()
        {
            [ModuleRole.Game] = new[] { ModuleRole.Game, ModuleRole.External },
            [ModuleRole.Integration] = new[] { ModuleRole.Game, ModuleRole.Integration, ModuleRole.External },
            [ModuleRole.Editor] = new[] { ModuleRole.Game, ModuleRole.Integration, ModuleRole.Editor, ModuleRole.Cook, ModuleRole.External },
            [ModuleRole.Cook] = new[] { ModuleRole.Game, ModuleRole.Cook, ModuleRole.External },
            [ModuleRole.Tool] = new[] { ModuleRole.Game, ModuleRole.Integration, ModuleRole.Editor, ModuleRole.Cook, ModuleRole.Tool, ModuleRole.External },
            [ModuleRole.App] = new[] { ModuleRole.Game, ModuleRole.Integration, ModuleRole.Editor, ModuleRole.Cook, ModuleRole.External },
        };

        // Zen 固有: 間にどのモジュールを挟んでも到達してはいけない組。
        private static readonly (string From, string To, string Why)[] ForbiddenPaths =
        {
            ("Renderer", "Engine", "描画は World を知らない(結線は RenderIntegration)"),
            ("Engine", "Renderer", "World は描画の実装を知らない(結線は RenderIntegration)"),
            ("Physics", "Engine", "物理は World を知らない(結線は PhysicsIntegration)"),
            ("Engine", "Physics", "World は物理の実装を知らない(結線は PhysicsIntegration)"),
        };

        // 既知の違反(2026-09-28 時点)。実行時(Game / Integration)→ cook の依存で、中身(形式の定義 / ロード時の処理 /
        // cook の処理 / ビルド順だけ)を調べてから解く(Plugins.md §7)。ここに足してはいけない。消えたら消す。
        private static readonly (string From, string To)[] KnownViolations =
        {
            ("Engine", "MeshCook"),
            ("Engine", "PlacementCook"),
            ("Engine", "TerrainCook"),
            ("Engine", "TextureCook"),
            ("Renderer", "MeshCook"),
            ("Renderer", "PlacementCook"),
            ("Renderer", "TerrainCook"),
            ("PhysicsIntegration", "MeshCook"),
            ("PhysicsIntegration", "PlacementCook"),
            ("RenderIntegration", "MeshCook"),
        };

        public static ModuleRole RoleOf(Project project) =>
            project is CommonProject common ? common.Role : ModuleRole.External;

        public static void Validate(Solution solution)
        {
            var errors = new SortedSet<string>(StringComparer.Ordinal);
            var seenKnownViolations = new HashSet<(string, string)>();

            foreach (Solution.Configuration solutionConf in solution.Configurations)
            {
                List<Project.Configuration> confs = solutionConf.IncludedProjectInfos
                    .Select(info => info.Configuration)
                    .Where(conf => conf != null)
                    .Distinct()
                    .ToList();

                // 直接のコード依存(宣言そのもの。リンクのために解決・伝播した結果ではない)。
                // ビルド順だけの依存(OnlyBuildOrder: シェーダーを先に焼く等)はコードを参照しないので対象外。
                var edges = new Dictionary<Project.Configuration, List<Project.Configuration>>();
                foreach (Project.Configuration conf in confs)
                {
                    edges[conf] = confs
                        .Where(other => other != conf && conf.HaveDependency(other.Project.GetType()))
                        .Where(other => conf.GetDependencySetting(other.Project.GetType()) != DependencySetting.OnlyBuildOrder)
                        .ToList();
                }

                foreach (Project.Configuration conf in confs)
                {
                    CheckPluginModuleDeclaration(conf, errors);
                    foreach (Project.Configuration dependency in edges[conf])
                    {
                        CheckEdge(conf, dependency, errors, seenKnownViolations);
                    }
                }

                foreach ((string from, string to, string why) in ForbiddenPaths)
                {
                    Project.Configuration start = confs.FirstOrDefault(conf => conf.Project.Name == from);
                    if (start == null)
                    {
                        continue;
                    }
                    List<string> path = FindPath(start, to, edges);
                    if (path != null)
                    {
                        errors.Add($"禁止経路 {from} → {to}({why}): {string.Join(" → ", path)}");
                    }
                }
            }

            // 既知の違反が解消されたら一覧から消させる(一覧が実態より広いまま残らないように)。
            if (solution is ZenSolution)
            {
                foreach ((string from, string to) in KnownViolations)
                {
                    if (!seenKnownViolations.Contains((from, to)))
                    {
                        errors.Add($"既知の違反 {from} → {to} はもう存在しません。Zen.Architecture.sharpmake.cs の KnownViolations から消してください。");
                    }
                }
            }

            if (errors.Count > 0)
            {
                throw new Error($"モジュール依存の規則違反({solution.Name}。Docs/Design/Plugins.md §4):\n  "
                    + string.Join("\n  ", errors));
            }
        }

        private static void CheckEdge(
            Project.Configuration conf, Project.Configuration dependency,
            SortedSet<string> errors, HashSet<(string, string)> seenKnownViolations)
        {
            ModuleRole fromRole = RoleOf(conf.Project);
            ModuleRole toRole = RoleOf(dependency.Project);
            string from = conf.Project.Name;
            string to = dependency.Project.Name;

            // 一般ルール(役割)。Test と External は何に依存してもよい。
            if (AllowedTargets.TryGetValue(fromRole, out ModuleRole[] allowed) && !allowed.Contains(toRole))
            {
                if (KnownViolations.Contains((from, to)))
                {
                    seenKnownViolations.Add((from, to));
                }
                else
                {
                    errors.Add($"{from}({fromRole})は {to}({toRole})に依存できません。");
                }
            }

            // プラグインの規則。
            PluginCatalog.PluginEntry targetPlugin = PluginCatalog.FindOwner(dependency.Project);
            if (targetPlugin == null)
            {
                return;
            }
            PluginCatalog.PluginEntry ownerPlugin = PluginCatalog.FindOwner(conf.Project);
            if (ownerPlugin == targetPlugin)
            {
                return;
            }
            // 再利用されるエンジンのライブラリは特定のプラグインを知らない。合成ルート(App)・テスト・ツールは知ってよい。
            if (ownerPlugin == null && fromRole != ModuleRole.App && fromRole != ModuleRole.Test && fromRole != ModuleRole.Tool)
            {
                errors.Add($"本体モジュール {from} がプラグイン {targetPlugin.Name} のモジュール {to} に依存しています。"
                    + "本体に差し込み口を作り、プラグイン側から登録してください。");
            }
            // プラグイン間の依存はモジュール依存から導く。依存先が無効なら自動では有効にしない: 解決結果に書き出し
            // (エディタがプロジェクトを開くときに聞く。Plugins.md §3)、生成は直し方を示して止める。
            if (!targetPlugin.Enabled)
            {
                string requiredBy = ownerPlugin?.Name ?? from;
                PluginCatalog.AddDisabledDependency(new PluginCatalog.DisabledDependency
                {
                    RequiredBy = requiredBy,
                    RequiredByPlugin = ownerPlugin != null,
                    RequiredByModule = from,
                    Plugin = targetPlugin.Name,
                    Module = to,
                });
                string disableRequirer = ownerPlugin != null ? $"、または {ownerPlugin.Name} = false にする" : "、または依存を外す";
                errors.Add($"{from}({requiredBy})が無効なプラグイン {targetPlugin.Name} のモジュール {to} を必要としています。"
                    + $"{PluginCatalog.SelectionSource} に `{targetPlugin.Name} = true` と書く{disableRequirer}。");
            }
        }

        // プラグインのフォルダにあるモジュールは .zplugin に載っていて、target が役割と合っていること。
        private static void CheckPluginModuleDeclaration(Project.Configuration conf, SortedSet<string> errors)
        {
            PluginCatalog.PluginEntry plugin = PluginCatalog.FindOwner(conf.Project);
            if (plugin == null)
            {
                return;
            }
            PluginCatalog.ModuleEntry module = PluginCatalog.FindModule(conf.Project);
            if (module == null)
            {
                errors.Add($"{conf.Project.Name} はプラグイン {plugin.Name} のフォルダにありますが {plugin.Name}.zplugin の modules にありません。");
                return;
            }
            ModuleRole role = RoleOf(conf.Project);
            bool consistent = module.Target switch
            {
                PluginCatalog.ModuleTarget.Game => role == ModuleRole.Game || role == ModuleRole.Integration,
                PluginCatalog.ModuleTarget.Editor => role == ModuleRole.Editor,
                PluginCatalog.ModuleTarget.Cook => role == ModuleRole.Cook,
                PluginCatalog.ModuleTarget.Test => role == ModuleRole.Test,
                _ => false,
            };
            if (!consistent)
            {
                errors.Add($"{plugin.Name}.zplugin の {module.Name}(target {module.Target})と .sharpmake.cs の役割 {role} が合いません。");
            }
        }

        private static List<string> FindPath(
            Project.Configuration start, string targetName,
            Dictionary<Project.Configuration, List<Project.Configuration>> edges)
        {
            var previous = new Dictionary<Project.Configuration, Project.Configuration> { [start] = null };
            var queue = new Queue<Project.Configuration>();
            queue.Enqueue(start);
            while (queue.Count > 0)
            {
                Project.Configuration current = queue.Dequeue();
                if (current != start && current.Project.Name == targetName)
                {
                    var path = new List<string>();
                    for (Project.Configuration node = current; node != null; node = previous[node])
                    {
                        path.Add(node.Project.Name);
                    }
                    path.Reverse();
                    return path;
                }
                foreach (Project.Configuration next in edges[current])
                {
                    if (!previous.ContainsKey(next))
                    {
                        previous[next] = current;
                        queue.Enqueue(next);
                    }
                }
            }
            return null;
        }
    }
}
