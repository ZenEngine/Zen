using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Reflection;
using System.Text.Json;
using System.Text.Json.Serialization;
using System.Threading.Tasks;
using ZenEditor.CLI.Bench;
using ZenEditor.Core;
using ZenEditor.Operations;
using ZenEditor.Operations.Contracts;

namespace ZenEditor.CLI.Handlers
{
    /// <summary>
    /// <c>bench.level-open</c> の headless 実装(EditorPerfMeasurement.md §3)。
    /// **計測は毎回、専用の子プロセスで行う**(回数 1 でも)。親(この handler を受けた CLI / MCP サーバー)は
    /// cook キャッシュの置き場を差し替えない・cook も走らせない。cold の一時フォルダを作って子へ渡し、時間切れなら子を
    /// プロセスツリーごと止め、**子の終了を確かめてから**一時フォルダを片付ける(残った cook が既定のキャッシュへ書く経路が無い)。
    /// プロセス内のメモリキャッシュの影響も毎回なくなる。成功した回の中央値を出し、失敗した回は中央値に入れず、
    /// 1 回でも失敗があれば非ゼロ終了にする(JSON は書く)。
    /// 子は zen.exe の全体オプション <see cref="BenchChildProcess.ChildOption"/> で子だと知る(operation の引数ではないので、
    /// MCP などから子の動作を直接呼べない)。cold の置き場は <see cref="BenchChildProcess.ColdCacheOption"/> で受け取る。
    /// </summary>
    internal sealed class BenchLevelOpenHandler(IServiceProvider services)
        : IOperationHandler<BenchLevelOpenRequest, BenchLevelOpenResponse>
    {
        private const int FormatVersion = 1;

        private static readonly JsonSerializerOptions Json = new()
        {
            WriteIndented = true,
            PropertyNamingPolicy = JsonNamingPolicy.CamelCase,
            DefaultIgnoreCondition = JsonIgnoreCondition.WhenWritingNull,
        };

        public async Task<BenchLevelOpenResponse> HandleAsync(BenchLevelOpenRequest request, OperationContext context)
        {
            if (request.Cold == request.Warm)
            {
                throw new OperationException("Specify exactly one of --cold or --warm.", OperationExitCode.InvalidArguments);
            }
            if (request.Repeat < 1)
            {
                throw new OperationException("--repeat must be 1 or more.", OperationExitCode.InvalidArguments);
            }
            if (!EditorPaths.HasProject)
            {
                throw new OperationException("bench level-open requires a project (--project <dir|.znproj>).",
                    OperationExitCode.InvalidArguments);
            }
            string mode = request.Cold ? "cold" : "warm";
            string output = Path.GetFullPath(request.Out ?? Path.Combine(EditorPaths.SavedDir, "Bench", "level-open",
                $"{DateTime.Now.ToString("yyyyMMdd-HHmmss", CultureInfo.InvariantCulture)}-{mode}.json"));
            Directory.CreateDirectory(Path.GetDirectoryName(output)!);

            bool isChild = BenchChildProcess.IsChild;
            if (isChild && request.Repeat != 1)
            {
                throw new OperationException("internal: a bench child process measures exactly one run.");
            }
            List<BenchRunResult> runs = isChild
                ? new List<BenchRunResult> { await RunAsChildAsync(request, context) }
                : await RunInChildProcessesAsync(request, output, context);

            BenchSummary summary = Summarize(runs, request.Warm);
            var report = new BenchReport(FormatVersion, "zen bench level-open", request.LevelPath, mode, !request.NoTelemetry,
                BenchEnvironment.Capture(), runs, summary);
            await File.WriteAllTextAsync(output, JsonSerializer.Serialize(report, Json));

            List<string> lines = SummaryLines(report, output);
            if (summary.FailedRuns > 0)
            {
                foreach (string line in lines)
                {
                    context.Info(line);
                }
                throw new OperationException(
                    $"{summary.FailedRuns} of {runs.Count} run(s) failed: " +
                    string.Join("; ", runs.Where(r => !r.Success).SelectMany(r => r.FailureReasons).Distinct().Take(5)) +
                    $" (details: {output})");
            }
            return new BenchLevelOpenResponse(request.LevelPath, mode, output, runs.Count, summary.FailedRuns,
                summary.MedianTotalMs, summary.MedianUiOccupiedMs, lines);
        }

        /// <summary>子プロセスとして 1 回測る(cold なら親が用意した置き場へ差し替える。片付けは親がする)。</summary>
        private async Task<BenchRunResult> RunAsChildAsync(BenchLevelOpenRequest request, OperationContext context)
        {
            string? coldCache = null;
            if (request.Cold)
            {
                coldCache = BenchChildProcess.ColdCache;
                if (string.IsNullOrEmpty(coldCache) || !Directory.Exists(coldCache))
                {
                    throw new OperationException($"internal: {BenchChildProcess.ColdCacheOption} is not an existing directory: '{coldCache}'");
                }
                EditorPaths.OverrideCookCacheDir(coldCache); // このプロセスはこの 1 回で終わる(戻さない)
                context.Info($"[bench] cold: cook cache -> {coldCache}");
            }
            var runner = new BenchLevelOpenRunner(services);
            return await runner.RunAsync(request.LevelPath, coldCache, !request.NoTelemetry, request.Timeline);
        }

        /// <summary>
        /// N 回とも新しいプロセスで測り、その runs[0] を集める。時間切れは子をツリーごと止める。cold の一時フォルダは
        /// 子の終了を確かめてから消す(終了を確かめられなければ消さずに残し、その旨を失敗理由に書く)。
        /// </summary>
        private static async Task<List<BenchRunResult>> RunInChildProcessesAsync(
            BenchLevelOpenRequest request, string output, OperationContext context)
        {
            var runs = new List<BenchRunResult>();
            TimeSpan timeout = TimeSpan.FromSeconds(Math.Max(1, request.TimeoutSeconds));
            for (int index = 0; index < request.Repeat; index++)
            {
                // 回ごとに一意な名前(前回の中断で残った結果を今回の結果として拾わない)。
                string childOut = Path.ChangeExtension(output, $".run{index}-{Guid.NewGuid():N}.json");
                string? coldCache = null;
                if (request.Cold)
                {
                    coldCache = Path.Combine(EditorPaths.SavedDir, "Bench", "tmp", Guid.NewGuid().ToString("N"));
                    Directory.CreateDirectory(coldCache);
                }

                // 子へ渡すものはすべて引数(全体オプション = 子の印・cold の置き場・親と同じ cook 用ツールの構成)。
                var args = new List<string>
                {
                    "--project", EditorPaths.ProjectFile,
                    BenchChildProcess.ChildOption,
                    ZenEditor.Core.Assets.EngineTools.CookToolsConfigurationOption,
                    ZenEditor.Core.Assets.EngineTools.FolderOf(ZenEditor.Core.Assets.EngineTools.CookToolsConfiguration),
                };
                if (coldCache != null)
                {
                    args.Add(BenchChildProcess.ColdCacheOption);
                    args.Add(coldCache);
                }
                args.AddRange(new[] { "bench", "level-open", request.LevelPath,
                    request.Cold ? "--cold" : "--warm", "--repeat", "1", "--out", childOut });
                if (request.NoTelemetry) { args.Add("--no-telemetry"); }
                if (!string.IsNullOrEmpty(request.Timeline))
                {
                    args.Add("--timeline");
                    args.Add(Path.GetFullPath(request.Timeline));
                }

                context.Info($"[bench] run {index + 1}/{request.Repeat} (new process)");
                BenchRunResult run;
                bool processesGone = false;
                try
                {
                    // 子とその子孫は Job で握り、時間切れならツリーごと止め、最後に「中が空」を確かめる(BenchChildProcess)。
                    BenchChildProcess.Result result = await BenchChildProcess.RunSelfAsync(
                        args, timeout, context.Cancellation);
                    processesGone = result.ProcessesGone;
                    run = result.StopNote != null
                        // 止めた回の結果ファイルは書きかけかもしれないので読まない。
                        ? new BenchRunResult { Level = request.LevelPath, Success = false, FailureReasons = new[] { result.StopNote } }
                        : AcceptChildRun(result.ExitCode, TryReadReport(childOut), result.Stdout, request.LevelPath);
                }
                catch (Exception e) when (e is not OperationCanceledException)
                {
                    run = new BenchRunResult
                    {
                        Level = request.LevelPath,
                        Success = false,
                        FailureReasons = new[] { $"bench parent failed while managing the child: {e.GetType().Name}: {e.Message}" },
                    };
                }
                finally
                {
                    if (File.Exists(childOut))
                    {
                        File.Delete(childOut);
                    }
                }

                if (coldCache != null)
                {
                    if (!processesGone)
                    {
                        // 子(または子孫)の終了を確かめられない = cook がまだ一時フォルダへ書いているかもしれない。消さずに残す。
                        run = run with
                        {
                            Success = false,
                            ColdCache = coldCache,
                            FailureReasons = run.FailureReasons
                                .Append($"the child process tree did not exit; the temporary cook cache was kept: {coldCache}").ToArray(),
                        };
                    }
                    else if (request.Keep)
                    {
                        run = run with { ColdCache = coldCache };
                    }
                    else
                    {
                        TryDeleteDirectory(coldCache, context.Info);
                    }
                }
                runs.Add(run);
                if (context.Cancellation.IsCancellationRequested)
                {
                    break;
                }
            }
            return runs;
        }

        /// <summary>子の結果ファイルを読む(無い・壊れている = null。失敗の扱いは <see cref="AcceptChildRun"/>)。</summary>
        private static BenchReport? TryReadReport(string path)
        {
            if (!File.Exists(path))
            {
                return null;
            }
            try
            {
                return JsonSerializer.Deserialize<BenchReport>(File.ReadAllText(path), Json);
            }
            catch (Exception e) when (e is JsonException or IOException or NotSupportedException)
            {
                return null;
            }
        }

        private static void TryDeleteDirectory(string directory, Action<string> info)
        {
            try
            {
                Directory.Delete(directory, recursive: true);
            }
            catch (Exception e) when (e is IOException or UnauthorizedAccessException)
            {
                info($"[bench] warning: could not delete the temporary cook cache {directory}: {e.Message}");
            }
        }

        /// <summary>
        /// 子プロセス 1 回分の結果を受け取る。結果がちょうど 1 回分あり、その成否と終了コードが整合するときだけ採用する
        /// (成功と書いてあるのに非ゼロ終了 / 失敗なのにゼロ終了は、どちらも信用せず失敗扱い)。
        /// </summary>
        internal static BenchRunResult AcceptChildRun(int exitCode, BenchReport? report, string stdout, string level)
        {
            if (report == null || report.Runs.Count != 1)
            {
                return Failed($"child process exited with {exitCode} without a single-run result: {stdout.Trim()}");
            }
            BenchRunResult run = report.Runs[0];
            if (run.Success != (exitCode == 0))
            {
                return run with
                {
                    Success = false,
                    FailureReasons = run.FailureReasons
                        .Append($"exit code {exitCode} does not match the reported result (success={run.Success})").ToArray(),
                };
            }
            return run;

            BenchRunResult Failed(string reason) => new() { Level = level, Success = false, FailureReasons = new[] { reason } };
        }

        /// <summary>中央値は成功した回だけで取る(失敗した回 = 処理が省かれた / 途中で止まった回を混ぜない)。</summary>
        internal static BenchSummary Summarize(IReadOnlyList<BenchRunResult> runs, bool warm)
        {
            BenchRunResult[] ok = runs.Where(r => r.Success && r.TotalMs != null).ToArray();
            return new BenchSummary(
                ok.Length, runs.Count - ok.Length,
                Median(ok.Select(r => r.TotalMs!.Value)),
                Median(ok.Select(r => r.OpenMs ?? 0)),
                Median(ok.Where(r => r.UiOccupiedMs != null).Select(r => r.UiOccupiedMs!.Value)),
                warm && runs.Any(r => r.CookedAssets is > 0));
        }

        private static double Median(IEnumerable<double> values)
        {
            double[] sorted = values.OrderBy(v => v).ToArray();
            if (sorted.Length == 0)
            {
                return 0;
            }
            int mid = sorted.Length / 2;
            return Math.Round(sorted.Length % 2 == 1 ? sorted[mid] : (sorted[mid - 1] + sorted[mid]) / 2, 3);
        }

        private static List<string> SummaryLines(BenchReport report, string output)
        {
            var lines = new List<string>
            {
                $"level-open {report.Mode}: {report.Level}  runs={report.Runs.Count} ok={report.Summary.SuccessfulRuns} failed={report.Summary.FailedRuns}",
                $"  total {report.Summary.MedianTotalMs:0} ms (open {report.Summary.MedianOpenMs:0} ms, UI occupied {report.Summary.MedianUiOccupiedMs:0} ms)  [median]",
            };
            if (report.Summary.WarmWasCold)
            {
                lines.Add("  note: --warm but assets were cooked (the cache was not warm)");
            }
            // 代表 1 回(成功した最初の回)の内訳。
            BenchRunResult? sample = report.Runs.FirstOrDefault(r => r.Success) ?? report.Runs.FirstOrDefault();
            if (sample != null)
            {
                lines.Add($"  entities {sample.Entities}, components {sample.Components}, asset paths {sample.RegisteredAssetPaths}, " +
                          $"cooked {sample.CookedAssets?.ToString(CultureInfo.InvariantCulture) ?? "?"}, " +
                          $"cpu {sample.Process?.CpuMs:0} ms, alloc {(sample.Process?.AllocatedBytes ?? 0) / (1024 * 1024)} MB");
                if (sample.Spans != null)
                {
                    lines.Add("  spans (sum over threads; parallel work can exceed wall time):");
                    foreach ((string name, BenchSpanStats stats) in sample.Spans.OrderByDescending(p => p.Value.TotalMs).Take(12))
                    {
                        lines.Add($"    {name,-22} {stats.TotalMs,10:0} ms  x{stats.Count,-6} max {stats.MaxMs:0} ms");
                    }
                }
                if (sample.Breakdown != null)
                {
                    lines.Add("  cook by type/result:");
                    foreach ((string name, BenchSpanStats stats) in sample.Breakdown
                                 .Where(p => p.Key.StartsWith("Cook.Run[", StringComparison.Ordinal)
                                             || p.Key.StartsWith("Cook.Resolve[", StringComparison.Ordinal))
                                 .OrderByDescending(p => p.Value.TotalMs).Take(12))
                    {
                        lines.Add($"    {name,-44} {stats.TotalMs,10:0} ms  x{stats.Count}");
                    }
                }
                if (sample.Counters != null)
                {
                    foreach ((string name, long value) in sample.Counters.OrderBy(p => p.Key, StringComparer.Ordinal))
                    {
                        lines.Add(name.StartsWith("zen.editor.hash.bytes", StringComparison.Ordinal)
                            ? $"  {name} = {value / (1024.0 * 1024.0):0.0} MB"
                            : $"  {name} = {value}");
                    }
                }
            }
            lines.Add($"  -> {output}");
            return lines;
        }
    }

    internal sealed record BenchSummary(
        int SuccessfulRuns, int FailedRuns, double MedianTotalMs, double MedianOpenMs, double MedianUiOccupiedMs, bool WarmWasCold);

    internal sealed record BenchReport(
        int FormatVersion, string Tool, string Level, string Mode, bool Telemetry, BenchEnvironment Environment,
        IReadOnlyList<BenchRunResult> Runs, BenchSummary Summary);

    /// <summary>結果の比較に要る環境(マシン名・ユーザー名は入れない)。</summary>
    internal sealed record BenchEnvironment(
        int LogicalCores, string Configuration, string Runtime, string Os, string GitHead, bool? GitDirty)
    {
        public static BenchEnvironment Capture()
        {
            string configuration = typeof(BenchEnvironment).Assembly
                .GetCustomAttribute<AssemblyConfigurationAttribute>()?.Configuration ?? "unknown";
            (string head, bool? dirty) = GitState();
            return new BenchEnvironment(System.Environment.ProcessorCount, configuration,
                System.Runtime.InteropServices.RuntimeInformation.FrameworkDescription,
                System.Runtime.InteropServices.RuntimeInformation.OSDescription, head, dirty);
        }

        // git が無い/リポジトリ外でも測定はする(記録上は "unavailable")。比較のための付帯情報で、測定の正しさには関わらない。
        private static (string Head, bool? Dirty) GitState()
        {
            string? head = RunGit("rev-parse HEAD");
            if (head == null)
            {
                return ("unavailable", null);
            }
            string? status = RunGit("status --porcelain --untracked-files=no");
            return (head.Trim(), status == null ? null : status.Trim().Length > 0);
        }

        private static string? RunGit(string arguments)
        {
            try
            {
                var start = new ProcessStartInfo("git", arguments)
                {
                    UseShellExecute = false,
                    RedirectStandardOutput = true,
                    RedirectStandardError = true,
                    WorkingDirectory = EditorPaths.ProjectDir,
                };
                using Process? process = Process.Start(start);
                if (process == null)
                {
                    return null;
                }
                string text = process.StandardOutput.ReadToEnd();
                process.WaitForExit();
                return process.ExitCode == 0 ? text : null;
            }
            catch (System.ComponentModel.Win32Exception)
            {
                return null; // git が PATH に無い
            }
        }
    }
}
