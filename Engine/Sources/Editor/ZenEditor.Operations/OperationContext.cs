using System;
using System.Collections.Generic;
using System.Threading;

namespace ZenEditor.Operations
{
    public enum DiagnosticLevel
    {
        Info,
        Warning,
        Error,
    }

    /// <summary>ハンドラが積む診断 1 件。CLI は人間向けには stdout/stderr、--json では envelope に載せる。</summary>
    public sealed record OperationDiagnostic(DiagnosticLevel Level, string Message);

    /// <summary>
    /// 1 回の operation 実行の文脈。キャンセル(timeout / $/cancelRequest)と診断の集約。
    /// ハンドラは <see cref="Cancellation"/> を見る義務がある(協調キャンセル)。
    /// </summary>
    public sealed class OperationContext
    {
        private readonly List<OperationDiagnostic> _diagnostics = new();
        private readonly object _lock = new();

        public OperationContext(CancellationToken cancellation, IReadOnlySet<string>? capabilities = null)
        {
            Cancellation = cancellation;
            Capabilities = capabilities ?? new HashSet<string>();
        }

        public CancellationToken Cancellation { get; }

        /// <summary>ホストが有効化している capability(例 "eval")。</summary>
        public IReadOnlySet<string> Capabilities { get; }

        public IReadOnlyList<OperationDiagnostic> Diagnostics
        {
            get
            {
                lock (_lock)
                {
                    return _diagnostics.ToArray();
                }
            }
        }

        public void Report(DiagnosticLevel level, string message)
        {
            lock (_lock)
            {
                _diagnostics.Add(new OperationDiagnostic(level, message));
            }
        }

        public void Info(string message) => Report(DiagnosticLevel.Info, message);

        public void Warning(string message) => Report(DiagnosticLevel.Warning, message);

        public void Error(string message) => Report(DiagnosticLevel.Error, message);
    }

    /// <summary>CLI 終了コード(Docs/Design/Operations.md §3)。JSON-RPC の error.data.exitCode にも載る。</summary>
    public static class OperationExitCode
    {
        public const int Success = 0;
        public const int Failure = 1;
        public const int InvalidArguments = 2;
        public const int EditorNotConnected = 3;
        public const int EvalException = 4;
        public const int Timeout = 5;
        /// <summary>実行方針(IOperationPolicy)で拒否された(AgentOperations.md §8)。</summary>
        public const int PolicyDenied = 6;
    }

    /// <summary>operation の失敗。メッセージは利用者向け、<see cref="ExitCode"/> は CLI の終了コード。</summary>
    public sealed class OperationException : Exception
    {
        public OperationException(string message, int exitCode = OperationExitCode.Failure, Exception? inner = null)
            : base(message, inner)
        {
            ExitCode = exitCode;
        }

        public int ExitCode { get; }

        /// <summary>次に何を試すか(AgentOperations.md §1。AI が自己修正するための 1 文。無ければ null)。</summary>
        public string? Hint { get; init; }
    }
}
