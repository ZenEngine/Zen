using System;
using System.Collections.Generic;

namespace ZenEditor.Operations.Contracts
{
    //--- 実行中エディタに対する操作(Target=Editor)。ハンドラは ZenEditor.Operations.Editor。---

    /// <summary><c>zen editor status</c> — 実行中エディタの状態(観察の入口)。</summary>
    [Operation("editor.status", Description = "Report the running editor's state (project, runtime, scene, capabilities)",
        Target = OperationTarget.Editor, ReadOnly = true, Affinity = ThreadAffinity.Ui, TimeoutSeconds = 10)]
    public sealed record EditorStatusRequest : IOperationRequest<EditorStatusResponse>;

    public sealed record EditorStatusResponse(
        int Pid,
        string ProjectPath,
        DateTimeOffset StartedAt,
        bool RuntimeConnected,
        int? RuntimePid,
        string? ActiveScenePath,
        IReadOnlyList<string> Capabilities,
        int OperationCount) : IHasSummary
    {
        public string Summary =>
            $"editor pid={Pid} project={ProjectPath} runtime={(RuntimeConnected ? $"connected (pid {RuntimePid})" : "not running")} "
            + $"scene={ActiveScenePath ?? "(none)"} operations={OperationCount}";
    }

    /// <summary><c>zen editor stop</c> — エディタを通常終了させる(未保存確認は GUI と同じ経路)。</summary>
    [Operation("editor.stop", Description = "Ask the running editor to shut down",
        Target = OperationTarget.Editor, Affinity = ThreadAffinity.Ui, TimeoutSeconds = 10)]
    public sealed record EditorShutdownRequest : IOperationRequest<EditorShutdownResponse>;

    public sealed record EditorShutdownResponse(bool Accepted) : IHasSummary
    {
        public string Summary => Accepted ? "Shutdown requested." : "Shutdown was not accepted.";
    }

    /// <summary>
    /// <c>zen editor start [--wait] [--exe &lt;path&gt;]</c> — エディタプロセスを起動する(headless 側で実行)。
    /// 起動した子は zen.exe の終了に巻き込まれない(デタッチ)。発見ファイルの出現まで待つと接続情報を返す。
    /// </summary>
    [Operation("editor.start", Description = "Launch the editor for the current project",
        Target = OperationTarget.Headless, TimeoutSeconds = 120, WritesAssets = false)]
    public sealed record EditorStartRequest : IOperationRequest<EditorStartResponse>
    {
        [Option("exe", Description = "Editor executable (default: ZEN_EDITOR_EXE or the dev layout next to zen.exe)")]
        public string? Exe { get; init; }

        [Option("wait", Description = "Wait until the editor's operation endpoint is up")]
        public bool Wait { get; init; } = true;

        [Option("timeout-seconds", Description = "How long to wait for the endpoint (default 90)")]
        public int TimeoutSeconds { get; init; } = 90;

        [Option("allow-eval", Description = "Start the editor with the eval capability enabled (trusted local development only)")]
        public bool AllowEval { get; init; }
    }

    public sealed record EditorStartResponse(int Pid, string Exe, int? Port) : IHasSummary
    {
        public string Summary => Port is { } p ? $"Editor started (pid {Pid}), operations endpoint on port {p}." : $"Editor started (pid {Pid}).";
    }
}
