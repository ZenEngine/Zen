using System;
using System.Collections.Generic;
using System.CommandLine;
using System.IO;
using System.Linq;
using System.Reflection;
using System.Threading.Tasks;
using Microsoft.Extensions.DependencyInjection;
using ZenEditor.Cli.Sdk;
using ZenEditor.Core;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Modules;

namespace ZenEditor.CLI
{
    /// <summary>
    /// Zen Editor のヘッドレス CLI。エディタ(Avalonia)を一切引かず、共有データ層
    /// (<see cref="DataModules"/>)だけで動く。コマンドは System.CommandLine + <see cref="ICliCommand"/> で、
    /// 組込み(import/cook)もプラグインも同じ口(ソースジェネレータ生成の provider)から集める。
    /// </summary>
    internal static class Program
    {
        private static async Task<int> Main(string[] args)
        {
            var argv = new List<string>(args);

            // two-phase の phase1: 全体オプション(--project / --content)を先取り(コマンドツリー構築前)。
            string? projectPath = ProjectArgs.TakeProjectPath(argv);
            string? contentDir = TakeOption(argv, "--content");

            // サブコマンドは大文字小文字を区別せず実行できる(先頭の非オプショントークンのみ小文字化。引数値は不変)。
            if (argv.Count > 0 && argv[0].Length > 0 && argv[0][0] != '-')
            {
                argv[0] = argv[0].ToLowerInvariant();
            }

            // コンテンツルート/レイアウトを確定(EditorPaths は static = UE FPaths 相当)。
            var roots = new List<PathPair>();
            ZenProject project = new();
            if (projectPath != null)
            {
                if (!ZenProject.TryLoad(projectPath, out project))
                {
                    return CliConsole.Fail($"Project not found or invalid: {projectPath}");
                }
                EditorPaths.ConfigureForProject(AppContext.BaseDirectory, projectPath);
                roots.AddRange(EditorPaths.ContentRoots); // /Game → Project/Assets
            }
            else
            {
                contentDir ??= DefaultContentDir();
                if (!string.IsNullOrEmpty(contentDir) && Directory.Exists(contentDir))
                {
                    roots.Add(new PathPair { RootPath = "/Assets", ContentPath = PathHelper.Normalize(contentDir) });
                }
                EditorPaths.Configure(AppContext.BaseDirectory, string.Empty); // プロジェクト無し
            }

            // project-scoped でプラグインをロード(.znproj の EnabledPlugins × 探索ディレクトリ)。再起動運用。
            IReadOnlyList<Assembly> pluginAssemblies = project.EnabledPlugins.Count > 0
                ? PluginLoader.LoadEnabled(project.EnabledPlugins, EditorPaths.PluginSearchDirs)
                : Array.Empty<Assembly>();

            // ヘッドレス composition: データ層モジュール + プラグインの IModule + マウント表。
            var services = new ServiceCollection();
            ModuleManager.RegisterAll(services, DataModules.Create());
            // マテリアル型/cooker(ヘッドレス可)。resave-assets / cook が 'MATL' を扱えるようにする。
            ModuleManager.RegisterAll(services, new[] { new ZenEditor.Material.MaterialModule() });
            ModuleManager.RegisterAll(services, PluginLoader.CollectModules(pluginAssemblies));
            services.AddSingleton<IContentMount>(new ContentMount(roots));
            using ServiceProvider provider = services.BuildServiceProvider();

            // 拡張ポイントへの貢献(型登録等)。エディタ App と同じ contract(composition root で一度だけ列挙)。
            foreach (IModuleContribution contribution in provider.GetServices<IModuleContribution>())
            {
                contribution.Contribute();
            }

            // 索引構築。--help / 引数なし では走査しない(大規模プロジェクトで help が重くならないように)。
            bool helpOrEmpty = argv.Count == 0 || argv.Any(a => a is "-h" or "--help" or "-?" or "--version");
            if (!helpOrEmpty)
            {
                await provider.GetRequiredService<IContentStore>().ScanAsync();
            }

            // two-phase の phase2: 生成 factory(組込み + 将来プラグイン)から RootCommand を投影。
            var root = new RootCommand("zen - Zen Editor headless CLI (import / cook). No UI.");
            foreach (Command command in CommandRegistry.Collect(provider, pluginAssemblies))
            {
                root.Subcommands.Add(command);
            }

            return root.Parse(argv).Invoke();
        }

        private static string? DefaultContentDir()
        {
            string? engine = Environment.GetEnvironmentVariable("ZEN_ENGINE_DIR");
            return string.IsNullOrEmpty(engine) ? null : Path.Combine(engine, "Assets");
        }

        // 全体オプション(--name value)を取り出して除去する(無ければ null)。--project は ProjectArgs が処理。
        private static string? TakeOption(List<string> args, string name)
        {
            int i = args.IndexOf(name);
            if (i < 0 || i + 1 >= args.Count)
            {
                return null;
            }
            string value = args[i + 1];
            args.RemoveRange(i, 2);
            return value;
        }
    }
}
