using System;
using System.Diagnostics;
using System.IO;
using System.Threading.Tasks;
using ZenEditor.Core;
using ZenEditor.Operations;
using ZenEditor.Operations.Contracts;
using ZenEditor.Operations.JsonRpc;

namespace ZenEditor.CLI.Handlers
{
    /// <summary>
    /// <c>editor.start</c>(headless): エディタ exe を探して起動し、発見ファイルの出現を待つ。
    /// 子は zen.exe から独立(Job Object に入れない・stdio を継がない)。
    /// </summary>
    internal sealed class EditorStartHandler : IOperationHandler<EditorStartRequest, EditorStartResponse>
    {
        public async Task<EditorStartResponse> HandleAsync(EditorStartRequest request, OperationContext context)
        {
            if (!EditorPaths.HasProject)
            {
                throw new OperationException("A project is required: pass --project <path.znproj>.", OperationExitCode.InvalidArguments);
            }
            string exe = ResolveEditorExe(request.Exe);
            if (!File.Exists(exe))
            {
                throw new OperationException($"Editor executable not found: {exe} (use --exe or set ZEN_EDITOR_EXE).", OperationExitCode.InvalidArguments);
            }

            // UseShellExecute=true: 子が zen.exe の stdio ハンドルを継承しない(継承すると `zen editor start | …` の
            // パイプをエディタが握り続けて呼び出し側が終わらない)。Job Object にも入れない=デタッチ。
            var start = new ProcessStartInfo(exe)
            {
                UseShellExecute = true,
                WorkingDirectory = Path.GetDirectoryName(exe)!,
            };
            start.ArgumentList.Add("--project");
            start.ArgumentList.Add(EditorPaths.ProjectFile); // App は .znproj のパスを受ける(ディレクトリ不可)
            start.ArgumentList.Add("--operations"); // 制御 API の待ち受けを必ず有効に(ユーザー設定で切っていても。起動の完了待ちが発見ファイルを見る)
            if (request.AllowEval)
            {
                start.ArgumentList.Add("--allow-eval"); // capability はエディタ起動引数でのみ有効化される
            }
            Process process = Process.Start(start) ?? throw new OperationException("Failed to start the editor process.");
            context.Info($"Started {exe} (pid {process.Id})");

            if (!request.Wait)
            {
                return new EditorStartResponse(process.Id, exe, null);
            }

            DateTime deadline = DateTime.UtcNow.AddSeconds(Math.Max(1, request.TimeoutSeconds));
            while (DateTime.UtcNow < deadline)
            {
                context.Cancellation.ThrowIfCancellationRequested();
                if (process.HasExited)
                {
                    throw new OperationException($"Editor exited during startup (code {process.ExitCode}).");
                }
                if (OperationDiscovery.Find(EditorPaths.SavedDir, process.Id) is { } endpoint)
                {
                    return new EditorStartResponse(process.Id, exe, endpoint.Port);
                }
                await Task.Delay(250, context.Cancellation);
            }
            throw new OperationException($"Editor (pid {process.Id}) did not publish an operations endpoint within {request.TimeoutSeconds}s.",
                OperationExitCode.Timeout);
        }

        /// <summary>--exe → ZEN_EDITOR_EXE → dev レイアウト(zen.exe と同じ構成の ZenEditor.App 出力)。</summary>
        internal static string ResolveEditorExe(string? explicitPath)
        {
            if (!string.IsNullOrEmpty(explicitPath))
            {
                return Path.GetFullPath(explicitPath);
            }
            string? env = Environment.GetEnvironmentVariable("ZEN_EDITOR_EXE");
            if (!string.IsNullOrEmpty(env))
            {
                return env;
            }
            // <Editor>/ZenEditor.CLI/bin/<Config>/net10.0/zen.exe → <Editor>/ZenEditor.App/bin/<Config>/net10.0/ZenEditor.App.exe
            string baseDir = AppContext.BaseDirectory.TrimEnd(Path.DirectorySeparatorChar, Path.AltDirectorySeparatorChar);
            string tfm = Path.GetFileName(baseDir);
            string config = Path.GetFileName(Path.GetDirectoryName(baseDir) ?? string.Empty);
            string? cliProject = Path.GetDirectoryName(Path.GetDirectoryName(Path.GetDirectoryName(baseDir))); // …/ZenEditor.CLI
            string? editorRoot = cliProject == null ? null : Path.GetDirectoryName(cliProject);              // …/Editor
            return editorRoot == null
                ? "ZenEditor.App.exe"
                : Path.Combine(editorRoot, "ZenEditor.App", "bin", config, tfm, "ZenEditor.App.exe");
        }
    }
}
