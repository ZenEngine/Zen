using System.Collections.Generic;
using System.Text.Json.Serialization;

namespace ZenEditor.Operations.Contracts
{
    //--- ランタイム(ゲーム実行)の起動・操作対象の選択・エディタ無しの一括実行(Docs/Design/RuntimeTargets.md §8)。---
    //  console.exec / viewport.screenshot / game.* / playtest.* は「操作対象」(シェルフの選択と同じ 1 つの状態)へ届く。
    //  エージェントは runtime.targets で候補を見て runtime.select で選ぶ(呼び出しごとの --target は持たない =
    //  UI とエージェントで宛先が食い違わない。設計 §8「勝手に宛先を変えない」)。

    /// <summary><c>zen runtime targets</c> — 接続中のランタイム(編集ビューポート+ゲーム実行)と現在の操作対象。</summary>
    [Operation("runtime.targets", Description = "List the runtimes connected to the editor (embedded viewport and launched/attached games) and which one runtime operations currently go to",
        Target = OperationTarget.Editor, ReadOnly = true, Affinity = ThreadAffinity.Any, TimeoutSeconds = 10)]
    public sealed record RuntimeTargetsRequest : IOperationRequest<RuntimeTargetsResponse>;

    public sealed record RuntimeTargetDto(
        long SessionId, string Name, string Purpose, int Pid, bool Connected, bool Active,
        bool EditorViewport, bool LaunchedByThisEditor, string RuntimeInstanceId, string ProjectDir);

    public sealed record RuntimeTargetsResponse(IReadOnlyList<RuntimeTargetDto> Targets, string ActiveName) : IHasSummary
    {
        public string Summary
        {
            get
            {
                var lines = new List<string> { $"operation target = {ActiveName}" };
                foreach (RuntimeTargetDto t in Targets)
                {
                    lines.Add($"{(t.Active ? "*" : " ")} {(t.Connected ? "[on ]" : "[off]")} session={t.SessionId} {t.Name} ({t.Purpose}, pid {t.Pid}){(t.LaunchedByThisEditor ? " launched-here" : string.Empty)}");
                }
                return string.Join(System.Environment.NewLine, lines);
            }
        }
    }

    /// <summary>
    /// <c>zen runtime select &lt;target&gt;</c> — 操作対象を選ぶ。名前 / pid / session id / RuntimeInstanceId のどれでも指定でき、
    /// <c>editor</c> で編集ビューポート(既定)へ戻す。複数一致は選ばずに候補を列挙して失敗する。
    /// </summary>
    [Operation("runtime.select", Description = "Choose which runtime console.exec / viewport.screenshot / game.* go to: a name, pid, session id or instance id from `runtime targets`, or `editor` for the embedded viewport (same state as the shelf selector)",
        Target = OperationTarget.Editor, ReadOnly = false, Affinity = ThreadAffinity.Any, TimeoutSeconds = 10)]
    public sealed record RuntimeSelectRequest : IOperationRequest<RuntimeSelectResponse>
    {
        [Argument(Description = "Target: name (e.g. Standalone), pid, session id, runtime instance id, or `editor`")]
        public string Target { get; init; } = string.Empty;
    }

    public sealed record RuntimeSelectResponse(RuntimeTargetDto Selected) : IHasSummary
    {
        public string Summary => $"operation target = {Selected.Name} (pid {Selected.Pid}, {(Selected.Connected ? "connected" : "disconnected")})";
    }

    /// <summary>
    /// <c>zen runtime launch [--level &lt;path&gt;] [--wait] [--timeout-seconds N]</c> — 保存済みレベルを cook してスタンドアロンの
    /// ゲームウィンドウで起動する(シェルフの「Standalone Game で起動」と同じ経路)。接続すると自動で操作対象になる。
    /// 以後は console.exec(例: <c>app.quit</c>)/ viewport.screenshot / game.* がそのゲームへ届く。
    /// </summary>
    [Operation("runtime.launch", Description = "Cook the level and start it as a standalone game window connected to the editor (becomes the operation target on connect). Use --level to pick a level other than the active one; stop it later with `console exec app.quit`",
        Target = OperationTarget.Editor, ReadOnly = false, Affinity = ThreadAffinity.Main, TimeoutSeconds = 600)]
    public sealed record RuntimeLaunchRequest : IOperationRequest<RuntimeLaunchResponse>
    {
        [Option("level", Description = "Virtual path of the level (default: the level open in the editor, which must be saved)")]
        public string? Level { get; init; }

        [Option("wait", Description = "Wait until the game connects to the editor (default true)")]
        public bool Wait { get; init; } = true;

        [Option("timeout-seconds", Description = "How long to wait for the connection (default 90)")]
        public int TimeoutSeconds { get; init; } = 90;
    }

    public sealed record RuntimeLaunchResponse(string Slot, int Pid, string Level, bool Connected, long? SessionId) : IHasSummary
    {
        public string Summary => Connected
            ? $"Launched {Slot} (pid {Pid}) for {Level}; connected as session {SessionId} and selected as the operation target."
            : $"Launched {Slot} (pid {Pid}) for {Level}; not connected yet.";
    }

    /// <summary>
    /// <c>zen runtime run &lt;level&gt; [--frames N] [--screenshot-frame N] [--at "frame:line;line" …]</c> —
    /// エディタ無しでランタイムを起動し、指定フレームで撮影して終了し、結果(スクリーンショット・ログ末尾・終了コード)を
    /// まとめて返す(CI / 「cook して動くか見る」を 1 コマンドにする)。MCP では画像も返る。
    /// </summary>
    [Operation("runtime.run", Description = "Headless check without the editor: cook the level (closure), start Zen-Entry on it, optionally run console lines, take a screenshot at a frame, exit at a frame, and return the screenshot path, exit code, and log tail (errors/warnings)",
        Target = OperationTarget.Headless, ReadOnly = false, TimeoutSeconds = 900, WritesAssets = false)]
    public sealed record RuntimeRunRequest : IOperationRequest<RuntimeRunResponse>
    {
        [Argument(Description = "Virtual path of the level (e.g. /Game/Sponza/PL_Sponza.znasset)")]
        public string Level { get; init; } = string.Empty;

        [Option("frames", Description = "Exit after this many frames (default 150)")]
        public int Frames { get; init; } = 150;

        [Option("screenshot-frame", Description = "Frame to capture (default frames-10; 0 = no screenshot)")]
        public int ScreenshotFrame { get; init; } = -1;

        [Option("at", Description = "Console lines to run at a frame, as \"<frame>:<line;line…>\" (repeatable), e.g. --at \"1:camera.set 0 2 5 0 -10\" --at \"140:app.quit\"")]
        public string[]? At { get; init; }

        [Option("cook", Description = "Cook the level closure first (default true)")]
        public bool Cook { get; init; } = true;

        [Option("play", Description = "Start in play mode (default true; false = editor-style free camera)")]
        public bool Play { get; init; } = true;

        [Option("experience", Description = "Experience (ScriptData) to play with instead of the project/level default: virtual path or GUID, or \"none\" (passed to the runtime as --experience)")]
        public string? Experience { get; init; }

        [Option("exe", Description = "Runtime executable (default: binaries/win64/<config>/Zen-Entry.exe found upward from zen.exe)")]
        public string? Exe { get; init; }

        [Option("log-lines", Description = "How many warning/error log lines to return (default 40)")]
        public int LogLines { get; init; } = 40;

        [Option("timeout-seconds", Description = "Kill the runtime if it has not exited after this (default 300)")]
        public int TimeoutSeconds { get; init; } = 300;
    }

    public sealed record RuntimeRunResponse(
        string Level, int Pid, int ExitCode, bool TimedOut, string? ScreenshotPath, string LogPath,
        int ErrorCount, int WarningCount, IReadOnlyList<string> LogTail, string CookSummary) : IHasSummary, IHasImage
    {
        public string Summary
        {
            get
            {
                var lines = new List<string>
                {
                    $"{Level}: exit={ExitCode}{(TimedOut ? " (timed out, killed)" : string.Empty)} errors={ErrorCount} warnings={WarningCount}",
                    $"screenshot: {ScreenshotPath ?? "(none)"}",
                    $"log: {LogPath}",
                    $"cook: {CookSummary}",
                };
                lines.AddRange(LogTail);
                return string.Join(System.Environment.NewLine, lines);
            }
        }

        [JsonIgnore] public byte[]? ImageBytes { get; init; }

        [JsonIgnore] public string? ImagePath => ScreenshotPath;

        [JsonIgnore] public string ImageMimeType => "image/png";
    }
}
