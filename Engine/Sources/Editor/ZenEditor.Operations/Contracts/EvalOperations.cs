using System.Text.Json.Nodes;

namespace ZenEditor.Operations.Contracts
{
    /// <summary>
    /// <c>zen editor eval "&lt;C#&gt;"</c> — エディタプロセス内で C# スクリプトを評価する(opt-in・trusted local development 専用)。
    /// 有効化はエディタ起動引数 <c>--allow-eval</c> のみ(クライアントから有効化する手段はない)。
    /// 停止保証なし: timeout 後もそのセッションのスレッド上で実行が残り得る(セッションは dead になる)。
    /// globals は限定 <c>EditorApi</c>(Log/Assets/Scenes/Selection/Commands)だが sandbox ではない。
    /// </summary>
    [Operation("editor.eval", Description = "Evaluate a C# script inside the editor process (opt-in: editor must be started with --allow-eval)",
        Target = OperationTarget.Editor, ReadOnly = false, Affinity = ThreadAffinity.Any, TimeoutSeconds = 30,
        Capabilities = new[] { "eval" })]
    public sealed record EditorEvalRequest : IOperationRequest<EditorEvalResponse>
    {
        [Argument(Description = "C# script. `Api` exposes Log/Assets/Scenes/Selection/Commands; the last expression is the result")]
        public string Code { get; init; } = string.Empty;

        [Option("session", Description = "Session name to keep variables between calls (default: \"default\")")]
        public string Session { get; init; } = "default";

        [Option("timeout-seconds", Description = "Per-call timeout (default 10). A timed-out session becomes dead")]
        public double TimeoutSeconds { get; init; } = 10;
    }

    public sealed record EditorEvalResponse(string Session, JsonNode? Value, string? ValueType, string Output) : IHasSummary
    {
        public string Summary => (Output.Length > 0 ? Output + System.Environment.NewLine : string.Empty)
            + (Value == null ? "(null)" : Value.ToJsonString()) + (ValueType != null ? $"  : {ValueType}" : string.Empty);
    }
}
