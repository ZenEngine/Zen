using System;
using System.Collections.Generic;
using System.CommandLine;
using System.CommandLine.Parsing;
using System.IO;
using System.Linq;
using System.Reflection;
using System.Threading.Tasks;
using Microsoft.Extensions.DependencyInjection;
using ZenEditor.Core;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Plugins;
using ZenEditor.Operations;
using ZenEditor.Operations.Hosting;

namespace ZenEditor.CLI
{
    /// <summary>
    /// Zen Editor のヘッドレス CLI(<c>zen.exe</c>)。エディタ(Avalonia)を一切引かず、共有データ層
    /// (<see cref="DataModules"/>)だけで動く。コマンドは operation 表(<c>ZenEditor.Operations</c> の単一定義)から
    /// <see cref="CliAdapter"/> が投影する。真実は Docs/Design/Operations.md。
    /// </summary>
    internal static class Program
    {
        private static async Task<int> Main(string[] args)
        {
            var argv = new List<string>(args);

            // phase1: 全体オプションを先取り(コマンドツリー構築前)。
            string? projectPath = ProjectArgs.TakeProjectPath(argv);
            string? contentDir = TakeOption(argv, "--content");
            bool json = argv.Remove("--json");
            int? editorPid = int.TryParse(TakeOption(argv, "--editor-pid"), out int parsedPid) ? parsedPid : null;

            // stdout 規律の機械的保証: --json では envelope 以外を stdout に 1 文字も出さない。
            // 生の stdout を退避し、Console.Out(第三者コードの WriteLine 含む)は stderr へ落とす。
            Stream? rawStdout = null;
            if (json)
            {
                rawStdout = Console.OpenStandardOutput();
                Console.SetOut(Console.Error);
            }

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
                    Console.Error.WriteLine($"error: Project not found or invalid: {projectPath}");
                    return OperationExitCode.InvalidArguments;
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

            // シリアライズ層の劣化警告(未知フィールド破棄・未知コンポーネント skip 等)は stderr。
            ZenEditor.Core.Serialization.SerializationDiagnostics.Warn = Console.Error.WriteLine;

            // 有効なプラグインの Editor モジュール(解決結果が正本。Docs/Design/Plugins.md §5)。ヘッドレスなので Runtime kind だけ。
            // 選択とビルドの食い違い・無効な依存は警告する(CLI はエージェントも使うので聞かない。直し方を出す)。
            IReadOnlyList<PluginModuleLoadResult> plugins = PluginLoading.LoadForCli(project);
            IReadOnlyList<Assembly> pluginAssemblies = plugins.Where(static p => p.Assembly != null).Select(static p => p.Assembly!).ToArray();

            using ServiceProvider provider = CliComposition.Build(roots, plugins.SelectMany(static p => p.Modules).ToArray());

            // 取り込み・cook の警告(テクスチャが見つからない等)は ILogService にしか出ない。エディタならログ窓に出るが、
            // CLI では誰も読まないまま「劣化した結果で成功」になるので stderr へ流す。
            provider.GetRequiredService<ZenEditor.Core.Services.ILogService>().Added += static entry =>
            {
                if (entry.Level >= ZenEditor.Core.Services.LogLevel.Warning)
                {
                    string level = entry.Level == ZenEditor.Core.Services.LogLevel.Warning ? "warning" : "error";
                    Console.Error.WriteLine(string.IsNullOrEmpty(entry.Category)
                        ? $"{level}: {entry.Message}"
                        : $"{level}: [{entry.Category}] {entry.Message}");
                }
            };

            // operation 表 = 契約アセンブリ + プラグイン。生成 binding も同じアセンブリ群から集める。
            Assembly[] operationAssemblies = new[] { typeof(OperationAttribute).Assembly }.Concat(pluginAssemblies).ToArray();
            OperationCatalog catalog = OperationCatalog.From(operationAssemblies);
            var invoker = new OperationInvoker(provider);

            // 索引構築は Headless 操作の実行時だけ(--help / Editor 操作では走らない)。
            var scan = new Lazy<Task>(() => provider.GetRequiredService<IContentStore>().ScanAsync());
            var editor = new EditorEndpoint(editorPid);
            async Task<OperationOutcome> Dispatch(OperationDescriptor descriptor, object request)
            {
                if (descriptor.Target == OperationTarget.Headless)
                {
                    // 書き込みの所有者(AgentOperations.md §8.4): エディタが同じプロジェクトで生きていればエディタへ委譲する。
                    if (descriptor.EditorOwnsWrites && editor.Find() != null)
                    {
                        return await editor.InvokeAsync(descriptor, request);
                    }
                    await scan.Value;
                    return await invoker.InvokeAsync(descriptor, request);
                }
                // Editor/Runtime 操作は発見ファイル経由で実行中エディタへ委譲(索引走査は不要)。
                return await editor.InvokeAsync(descriptor, request);
            }

            // `zen mcp`: MCP サーバー(stdio)。envelope と同じ理由で生 stdout を退避し、Console.Out は stderr へ。
            if (argv.Count > 0 && argv[0] == "mcp")
            {
                Stream mcpStdout = rawStdout ?? Console.OpenStandardOutput();
                if (rawStdout == null)
                {
                    Console.SetOut(Console.Error);
                }
                using var cts = new System.Threading.CancellationTokenSource();
                Console.CancelKeyPress += (_, e) => { e.Cancel = true; cts.Cancel(); };
                return await new McpAdapter(catalog, Dispatch, editor).RunAsync(Console.OpenStandardInput(), mcpStdout, cts.Token);
            }

            var output = new CliOutput(json, rawStdout);
            var root = new RootCommand("zen - Zen Editor CLI (headless import/cook, editor control). No UI.");
            CliAdapter.Populate(root, catalog, CliAdapter.CollectBindings(operationAssemblies), Dispatch, output);

            ParseResult parsed = root.Parse(argv);
            if (parsed.Errors.Count > 0)
            {
                // 引数エラーは System.CommandLine に出力させず、envelope/終了コード 2 の規約で返す(人間向けは従来どおり)。
                return output.WriteParseErrors(parsed);
            }
            return await parsed.InvokeAsync();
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
