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
            // 実行方針を厳しくする全体オプション(AgentOperations.md §8。設定の禁止を外すことはできない)。
            bool readOnly = argv.Remove("--read-only");
            IReadOnlyList<string> deny = ZenEditor.Operations.Headless.OperationPolicyBuilder.SplitArgument(TakeOption(argv, "--deny"));
            // cook 用ツールの構成と cook のキャッシュ置き場(EditorPerfMeasurement.md §9)。エディタや検査の親プロセスが、子の zen.exe を
            // 自分と同じ構成 / 別の置き場で cook させるために渡す。ツールを解決する前(ここ)に確定する。
            string? cookToolsConfig = TakeOption(argv, EngineTools.CookToolsConfigurationOption);
            if (cookToolsConfig != null)
            {
                if (!EngineTools.TryParseConfiguration(cookToolsConfig, out NativeConfiguration cookToolsConfiguration))
                {
                    Console.Error.WriteLine(
                        $"error: {EngineTools.CookToolsConfigurationOption} '{cookToolsConfig}' is not a native configuration (use debug or profile).");
                    return OperationExitCode.InvalidArguments;
                }
                EngineTools.SetConfiguredCookToolsConfiguration(cookToolsConfiguration);
            }
            string? cookCacheDir = TakeOption(argv, EditorPaths.CookCacheDirOption);
            if (cookCacheDir != null)
            {
                if (string.IsNullOrWhiteSpace(cookCacheDir))
                {
                    Console.Error.WriteLine($"error: {EditorPaths.CookCacheDirOption} needs a directory.");
                    return OperationExitCode.InvalidArguments;
                }
                EditorPaths.OverrideCookCacheDir(cookCacheDir.Trim());
            }
            string? meshletVariant = TakeOption(argv, EngineTools.MeshletVariantOption);
            if (meshletVariant != null)
            {
                if (string.IsNullOrWhiteSpace(meshletVariant))
                {
                    Console.Error.WriteLine($"error: {EngineTools.MeshletVariantOption} needs a variant (e.g. V3+R1.03+F0+X3+L).");
                    return OperationExitCode.InvalidArguments;
                }
                EngineTools.SetMeshletCookVariant(meshletVariant);
            }
            // ベンチの親が子プロセスに付ける印(Bench.BenchChildProcess)。起動引数でしか立たない = MCP の呼び出しからは立てられない。
            bool benchChild = argv.Remove(Bench.BenchChildProcess.ChildOption);
            Bench.BenchChildProcess.ConfigureCurrentProcess(benchChild, TakeOption(argv, Bench.BenchChildProcess.ColdCacheOption));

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
                // プロジェクト無しのコンテンツルートは --content で明示したときだけ(暗黙の既定は無い)。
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
            // 操作が自分の診断へ写しているログ(LogCapture の途中)は、応答の診断として出るのでここでは出さない(二重にしない)。
            provider.GetRequiredService<ZenEditor.Core.Services.ILogService>().Added += static entry =>
            {
                if (entry.Level >= ZenEditor.Core.Services.LogLevel.Warning && !ZenEditor.Core.Services.LogCapture.IsCapturing)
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
            // 実行方針 = プロジェクト設定(Config/Operations.toml)+ 上の引数。このプロセスで実行する op は OperationInvoker が、
            // エディタへ委譲する op は振り分け(OperationRouter)が、同じ方針で判定する。
            var policy = new ZenEditor.Operations.Headless.ProjectOperationPolicy(
                ZenEditor.Operations.Headless.OperationsProjectSettings.ProjectConfigDir, readOnly, deny);
            _ = policy.Current();
            if (policy.LoadError.Length > 0)
            {
                Console.Error.WriteLine($"warning: the operations policy could not be read ({policy.LoadError}); running read-only until it is fixed.");
            }
            var invoker = new OperationInvoker(provider, policy: policy);

            // 索引構築は Headless 操作の実行時だけ(--help / Editor 操作では走らない)。
            var scan = new Lazy<Task>(() => provider.GetRequiredService<IContentStore>().ScanAsync());
            var editor = new EditorEndpoint(editorPid);
            // 振り分け(Operations.md §3.1): 入口(CLI / MCP)は実行ホストを知らない。索引走査はこのプロセスで実行するときだけ。
            var router = new OperationRouter(invoker, editor, prepareLocal: () => scan.Value);
            Task<OperationOutcome> Dispatch(OperationDescriptor descriptor, object request) => router.DispatchAsync(descriptor, request);

            // `zen mcp`: MCP サーバー(stdio)。envelope と同じ理由で生 stdout を退避し、Console.Out は stderr へ。
            // 引数なしの `zen mcp` だけがサーバー。`zen mcp config` などの下位コマンドは通常の operation(下のコマンドツリー)。
            if (argv.Count == 1 && argv[0] == "mcp")
            {
                Stream mcpStdout = rawStdout ?? Console.OpenStandardOutput();
                if (rawStdout == null)
                {
                    Console.SetOut(Console.Error);
                }
                using var cts = new System.Threading.CancellationTokenSource();
                Console.CancelKeyPress += (_, e) => { e.Cancel = true; cts.Cancel(); };
                return await new McpAdapter(catalog, Dispatch, editor, remotePolicy: router.CheckRemote).RunAsync(Console.OpenStandardInput(), mcpStdout, cts.Token);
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
            int exitCode = await parsed.InvokeAsync();
            // メインスレッドへ Post された継続が投げて誰も受け取らなかった例外(op の応答には載らない。発生時に stderr へは出ている)。黙って成功で終えない。
            if (provider.GetRequiredService<MainThreadInvoker>().Fault != null)
            {
                return exitCode == OperationExitCode.Success ? OperationExitCode.Failure : exitCode;
            }
            return exitCode;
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
