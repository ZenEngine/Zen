using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Reflection;
using System.Threading;
using System.Threading.Tasks;
using ZenEditor.Operations;
using ZenEditor.Platform.Windows;

namespace ZenEditor.CLI.Bench
{
    /// <summary>
    /// ベンチ・検査が自分自身(zen)を子プロセスとして起動し、終わるまで面倒を見る共通部品。
    /// 子とその子孫は Job Object(Windows)で握り、時間切れ・キャンセルではツリーごと止め、最後に Job ごと止めて
    /// **中が空になったことを確かめてから**返す(呼び出し側は戻った後に一時フォルダを片付けてよいかを <see cref="Result.ProcessesGone"/> で判断する)。
    /// </summary>
    internal static class BenchChildProcess
    {
        /// <summary>時間切れで止めたあと、子と子孫が終わるのを待つ上限。</summary>
        private static readonly TimeSpan KillWait = TimeSpan.FromSeconds(60);

        internal sealed record Result(bool Exited, int ExitCode, string Stdout, string? StopNote, bool ProcessesGone);

        // ===== 親から子への受け渡し(zen.exe の全体オプション。Program が起動時に取り出して ConfigureCurrentProcess へ入れる) =====
        // operation の引数にしないのは、MCP などの呼び出しから子の動作を直接呼べないようにするため(起動引数でしか立たない)。

        /// <summary>親が子プロセスに付ける印。これがあるときだけ、このプロセスの中で 1 回測る(<c>bench level-open</c>)。</summary>
        public const string ChildOption = "--bench-child";

        /// <summary>cold のとき、親が用意した空の cook キャッシュ置き場(子はここへ差し替えて測る)。</summary>
        public const string ColdCacheOption = "--bench-cold-cache";

        /// <summary>このプロセスはベンチの親が起動した子か(<see cref="ChildOption"/>)。</summary>
        public static bool IsChild { get; private set; }

        /// <summary>このプロセスへ渡された cold の cook キャッシュ置き場(<see cref="ColdCacheOption"/>。無ければ null)。</summary>
        public static string? ColdCache { get; private set; }

        /// <summary>起動引数から取り出した値を入れる(Program が起動時に 1 回)。</summary>
        public static void ConfigureCurrentProcess(bool isChild, string? coldCache)
        {
            IsChild = isChild;
            ColdCache = string.IsNullOrEmpty(coldCache) ? null : coldCache;
        }

        /// <summary>自分自身を起動するコマンド(apphost なら exe、<c>dotnet zen.dll</c> なら dotnet + dll)。</summary>
        public static (string Exe, List<string> Args) SelfCommand()
        {
            string processPath = Environment.ProcessPath
                ?? throw new OperationException("cannot determine the current executable to start a child process");
            if (string.Equals(Path.GetFileNameWithoutExtension(processPath), "dotnet", StringComparison.OrdinalIgnoreCase))
            {
                string dll = Assembly.GetEntryAssembly()?.Location
                    ?? throw new OperationException("cannot determine the entry assembly to start a child process");
                return (processPath, new List<string> { dll });
            }
            return (processPath, new List<string>());
        }

        /// <summary>
        /// zen を引数付きで起動し、終わるまで(時間切れならツリーごと止めて)待つ。標準エラーは親へそのまま流す。
        /// 子へ渡すものはすべて引数に書く(全体オプションを含む。環境変数では渡さない = コマンド行に残る)。
        /// </summary>
        public static async Task<Result> RunSelfAsync(
            IEnumerable<string> arguments, TimeSpan timeout, CancellationToken cancellation)
        {
            (string exe, List<string> args) = SelfCommand();
            args.AddRange(arguments);
            var start = new ProcessStartInfo(exe) { UseShellExecute = false, RedirectStandardOutput = true };
            foreach (string arg in args)
            {
                start.ArgumentList.Add(arg);
            }

            // 子とその子孫(cooker が起動するシェーダコンパイラ等)を 1 つの Job に入れる。Windows は親の終了で子を止めないので、
            // 例外で終わっても時間切れで止めても、最後に Job ごと止めて「中が空」を確かめる。
            using ProcessJob? job = OperatingSystem.IsWindows() ? ProcessJob.CreateKillOnClose() : null;
            using Process child = Process.Start(start) ?? throw new OperationException($"could not start {exe}");
            if (job != null && OperatingSystem.IsWindows())
            {
                job.Assign(child);
            }
            Task<string> stdout = child.StandardOutput.ReadToEndAsync();
            bool exited = await WaitForExitAsync(child, timeout, cancellation);
            string? stopNote = null;
            if (!exited)
            {
                try { child.Kill(entireProcessTree: true); } catch (InvalidOperationException) { /* もう終わっている */ }
                exited = await WaitForExitAsync(child, KillWait, default);
                stopNote = cancellation.IsCancellationRequested
                    ? "canceled; the child process tree was killed"
                    : $"timed out after {timeout.TotalSeconds:0} s; the child process tree was killed";
            }

            bool processesGone;
            if (job != null && OperatingSystem.IsWindows())
            {
                job.Terminate();
                processesGone = exited && job.WaitUntilEmpty(KillWait);
            }
            else
            {
                processesGone = exited;
            }
            string text = exited ? await stdout : string.Empty;
            return new Result(exited, exited ? child.ExitCode : -1, text, stopNote, processesGone);
        }

        /// <summary>子の終了を待つ(時間切れ・キャンセルで false。例外にしない)。</summary>
        public static async Task<bool> WaitForExitAsync(Process child, TimeSpan timeout, CancellationToken cancellation)
        {
            using var limit = CancellationTokenSource.CreateLinkedTokenSource(cancellation);
            limit.CancelAfter(timeout);
            try
            {
                await child.WaitForExitAsync(limit.Token);
                return true;
            }
            catch (OperationCanceledException)
            {
                return child.HasExited;
            }
        }
    }
}
