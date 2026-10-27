using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Text;
using System.Threading;
using System.Threading.Tasks;
using ZenEditor.Core;
using ZenEditor.Core.Assets;
using ZenEditor.Operations;
using ZenEditor.Operations.Contracts;

namespace ZenEditor.CLI.Handlers
{
    /// <summary>
    /// <c>runtime.run</c>(headless): エディタ無しで「cook → Zen-Entry 起動 → 指定フレームで撮影 → 指定フレームで終了」を
    /// 1 回の operation にまとめ、スクリーンショット・ログ末尾(警告/エラー)・終了コードを返す。
    /// ランタイム側の自動化オプション(<c>--screenshot-frame / --exit-frame / --exec-at</c>)を包むだけで、
    /// フレーム番号の手計算とログの grep を呼び手から無くすのが目的(CI と「cook して動くか見る」用)。
    /// エディタに繋いだ対話的な操作は <c>runtime.launch</c> + <c>console.exec</c> / <c>viewport.screenshot</c>。
    /// </summary>
    internal sealed class RuntimeRunHandler(IOperationHandler<CookRequest, CookResponse> cook, IAssetRegistry registry)
        : IOperationHandler<RuntimeRunRequest, RuntimeRunResponse>
    {
        public async Task<RuntimeRunResponse> HandleAsync(RuntimeRunRequest request, OperationContext context)
        {
            if (!EditorPaths.HasProject)
            {
                throw new OperationException("A project is required: pass --project <path.znproj>.", OperationExitCode.InvalidArguments);
            }
            string levelPath = request.Level.Trim();
            if (levelPath.Length == 0)
            {
                throw new OperationException("Level is required (virtual path).", OperationExitCode.InvalidArguments);
            }
            if (!levelPath.EndsWith(AssetFile.Extension, StringComparison.OrdinalIgnoreCase))
            {
                levelPath += AssetFile.Extension;
            }
            if (!registry.TryGetAsset(levelPath, out AssetRecord _))
            {
                throw new OperationException($"Level not found: {request.Level}", OperationExitCode.InvalidArguments)
                {
                    Hint = "Pass the virtual path, e.g. /Game/Sponza/PL_Sponza.znasset (see `assets find`).",
                };
            }
            if (request.Frames <= 0)
            {
                throw new OperationException("--frames must be positive.", OperationExitCode.InvalidArguments);
            }
            var execAt = new List<string>();
            foreach (string entry in request.At ?? Array.Empty<string>())
            {
                int colon = entry.IndexOf(':');
                if (colon <= 0 || !long.TryParse(entry.AsSpan(0, colon), out long frame) || frame <= 0 || colon + 1 >= entry.Length)
                {
                    throw new OperationException($"--at must be \"<frame>:<line;line…>\" with frame >= 1: '{entry}'", OperationExitCode.InvalidArguments);
                }
                execAt.Add(entry);
            }
            string exe = ResolveRuntimeExe(request.Exe);
            if (!File.Exists(exe))
            {
                throw new OperationException($"Runtime executable not found: {exe} (build the runtime, or pass --exe <path>).",
                    OperationExitCode.InvalidArguments);
            }

            // 差し替える構成(Experience)。仮想パスなら登録を確かめ、cook の閉包にも入れる(ScriptData は cooked を読む型で、
            // レベルの閉包に入るのは既定の構成だけ)。GUID / "none" はそのまま渡す(GUID の構成は呼び手が cook 済みであること)。
            string? experience = string.IsNullOrWhiteSpace(request.Experience) ? null : request.Experience.Trim();
            string? experiencePath = null;
            if (experience != null && experience.StartsWith('/'))
            {
                experiencePath = experience.EndsWith(AssetFile.Extension, StringComparison.OrdinalIgnoreCase)
                    ? experience
                    : experience + AssetFile.Extension;
                if (!registry.TryGetAsset(experiencePath, out AssetRecord _))
                {
                    throw new OperationException($"Experience not found: {request.Experience}", OperationExitCode.InvalidArguments)
                    {
                        Hint = "Pass the virtual path of a Script Data asset, e.g. /Game/Data/EX_Foo.znasset (see `assets find`), a GUID, or \"none\".",
                    };
                }
                experience = experiencePath[..^AssetFile.Extension.Length];
            }

            // 1) cook(閉包)。鮮度はマニフェストが見るので、最新なら一瞬で up to date が返る。
            string cookSummary = "(skipped)";
            if (request.Cook)
            {
                CookResponse cooked = await cook.HandleAsync(
                    new CookRequest { AssetPath = levelPath, Runtime = true, Closure = true }, context);
                cookSummary = cooked.Summary;
                context.Info(cooked.Summary);
                if (experiencePath != null)
                {
                    CookResponse cookedExperience = await cook.HandleAsync(
                        new CookRequest { AssetPath = experiencePath, Runtime = true, Closure = true }, context);
                    cookSummary = $"{cookSummary}; experience: {cookedExperience.Summary}";
                    context.Info(cookedExperience.Summary);
                }
            }

            // 2) 起動。出力は Saved/Logs へ落とす(ランタイムはログを stderr に書く)。
            string stamp = DateTime.Now.ToString("yyyyMMdd_HHmmss_fff");
            string logDir = EditorPaths.SavedSubDir("Logs");
            Directory.CreateDirectory(logDir);
            string logPath = Path.GetFullPath(Path.Combine(logDir, $"runtime-run_{stamp}.log"));
            string screenshotDir = EditorPaths.SavedSubDir("ScreenShots");
            string screenshotName = $"runtime-run_{stamp}";
            // 既定の撮影フレーム = 終了の 10 フレーム前。ただし --at で app.quit をそれより前に置いたなら、その quit と同じ
            // フレームで撮る(同一フレームなら撮影→終了の順に処理されるので取れる。quit の後は 1 枚も撮れない)。
            int screenshotFrame = request.ScreenshotFrame < 0 ? Math.Max(1, request.Frames - 10) : request.ScreenshotFrame;
            if (request.ScreenshotFrame < 0)
            {
                foreach (string entry in execAt)
                {
                    int colon = entry.IndexOf(':');
                    if (entry.AsSpan(colon + 1).Contains("app.quit", StringComparison.Ordinal)
                        && int.TryParse(entry.AsSpan(0, colon), out int quitFrame) && quitFrame < screenshotFrame)
                    {
                        screenshotFrame = quitFrame;
                    }
                }
            }
            string levelIdentity = levelPath[..^AssetFile.Extension.Length];

            var start = new ProcessStartInfo(exe)
            {
                WorkingDirectory = Path.GetDirectoryName(exe) ?? string.Empty,
                UseShellExecute = false,
                RedirectStandardOutput = true,
                RedirectStandardError = true,
                CreateNoWindow = false,
                StandardErrorEncoding = Encoding.UTF8,
                StandardOutputEncoding = Encoding.UTF8,
            };
            start.ArgumentList.Add("--project=" + EditorPaths.ProjectDir);
            start.ArgumentList.Add("--level=" + levelIdentity);
            start.ArgumentList.Add("--noeditorlink");
            if (request.Play)
            {
                start.ArgumentList.Add("--play");
            }
            if (experience != null)
            {
                // 起動構成の差し替え(例: 無人検証用の自動操縦の構成)。既定の構成は資産と Game.toml に残したまま、引数で選ぶ。
                start.ArgumentList.Add("--experience=" + experience);
            }
            start.ArgumentList.Add("--exit-frame=" + request.Frames);
            if (screenshotFrame > 0)
            {
                start.ArgumentList.Add("--screenshot-frame=" + screenshotFrame);
                start.ArgumentList.Add("--screenshot-name=" + screenshotName);
            }
            foreach (string entry in execAt)
            {
                start.ArgumentList.Add("--exec-at=" + entry);
            }

            var errors = new List<string>();
            var warnings = new List<string>();
            var logLock = new object();
            using var log = new StreamWriter(logPath, append: false, new UTF8Encoding(false));
            void OnLine(string? line)
            {
                if (line == null)
                {
                    return;
                }
                lock (logLock)
                {
                    log.WriteLine(line);
                    if (line.Contains("][Error]", StringComparison.Ordinal) || line.Contains("][Fatal]", StringComparison.Ordinal))
                    {
                        errors.Add(line);
                    }
                    else if (line.Contains("][Warning]", StringComparison.Ordinal))
                    {
                        warnings.Add(line);
                    }
                }
            }

            using var process = new Process { StartInfo = start };
            process.OutputDataReceived += (_, e) => OnLine(e.Data);
            process.ErrorDataReceived += (_, e) => OnLine(e.Data);
            DateTime started = DateTime.UtcNow;
            if (!process.Start())
            {
                throw new OperationException("Failed to start the runtime process.");
            }
            process.BeginOutputReadLine();
            process.BeginErrorReadLine();
            context.Info($"Started {exe} (pid {process.Id}): {string.Join(" ", start.ArgumentList)}");

            bool timedOut = false;
            using (var timeout = new CancellationTokenSource(TimeSpan.FromSeconds(Math.Max(1, request.TimeoutSeconds))))
            using (CancellationTokenSource linked = CancellationTokenSource.CreateLinkedTokenSource(timeout.Token, context.Cancellation))
            {
                try
                {
                    await process.WaitForExitAsync(linked.Token);
                }
                catch (OperationCanceledException)
                {
                    timedOut = true;
                    try { process.Kill(entireProcessTree: true); } catch { /* best effort */ }
                    await process.WaitForExitAsync(CancellationToken.None);
                    context.Cancellation.ThrowIfCancellationRequested();
                    context.Warning($"The runtime did not exit within {request.TimeoutSeconds}s and was killed.");
                }
            }
            process.WaitForExit(); // 非同期リーダの flush を待つ(DataReceived の残りを取り込む)
            lock (logLock) { log.Flush(); }

            // 3) 成果物: 名前指定したスクリーンショット(無ければ起動後に増えた最新ファイルで代替)。
            string? screenshot = null;
            if (screenshotFrame > 0)
            {
                string expected = Path.Combine(screenshotDir, screenshotName + ".png");
                if (File.Exists(expected))
                {
                    screenshot = Path.GetFullPath(expected);
                }
                else if (Directory.Exists(screenshotDir))
                {
                    screenshot = Directory.GetFiles(screenshotDir, "*.png")
                        .Select(f => new FileInfo(f))
                        .Where(f => f.LastWriteTimeUtc >= started)
                        .OrderByDescending(f => f.LastWriteTimeUtc)
                        .Select(f => f.FullName)
                        .FirstOrDefault();
                }
                if (screenshot == null)
                {
                    context.Warning($"No screenshot was written (expected frame {screenshotFrame}; the runtime exited at code {process.ExitCode}).");
                }
            }

            IReadOnlyList<string> tail;
            lock (logLock)
            {
                tail = errors.Concat(warnings).TakeLast(Math.Max(0, request.LogLines)).ToArray();
            }
            byte[]? png = screenshot != null ? await File.ReadAllBytesAsync(screenshot, context.Cancellation) : null;
            return new RuntimeRunResponse(
                levelPath, process.Id, process.ExitCode, timedOut,
                screenshot == null ? null : PathHelper.Normalize(screenshot), PathHelper.Normalize(logPath),
                errors.Count, warnings.Count, tail, cookSummary)
            {
                ImageBytes = png,
            };
        }

        /// <summary>
        /// --exe → dev レイアウト(zen.exe から上方向に binaries/win64 を探し、zen.exe と同じ構成
        /// (Debug→debug / Release→retail)→ 他の構成の順)。エディタ側の RuntimeLocator と同じ規則。
        /// </summary>
        internal static string ResolveRuntimeExe(string? explicitPath)
        {
            if (!string.IsNullOrEmpty(explicitPath))
            {
                return Path.GetFullPath(explicitPath);
            }
#if DEBUG
            string[] configs = { "debug", "profile", "retail" };
#else
            string[] configs = { "retail", "profile", "debug" };
#endif
            for (DirectoryInfo? dir = new DirectoryInfo(AppContext.BaseDirectory); dir != null; dir = dir.Parent)
            {
                string bin = Path.Combine(dir.FullName, "binaries", "win64");
                if (!Directory.Exists(bin))
                {
                    continue;
                }
                foreach (string config in configs)
                {
                    string exe = Path.Combine(bin, config, "Zen-Entry.exe");
                    if (File.Exists(exe))
                    {
                        return exe;
                    }
                }
            }
            return "Zen-Entry.exe";
        }
    }
}
