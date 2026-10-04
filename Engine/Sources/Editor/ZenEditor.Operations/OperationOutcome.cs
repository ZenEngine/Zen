using System;
using System.Collections.Generic;

namespace ZenEditor.Operations
{
    /// <summary>失敗の種別。CLI 終了コードと JSON-RPC エラーコードの両方へ写像できる粒度。</summary>
    public enum OperationErrorKind
    {
        Failed,
        InvalidArguments,
        CapabilityMissing,
        Timeout,
        Cancelled,
        NotConnected,
        NoHandler,
        PolicyDenied,
    }

    /// <summary>実行ホストの名前(応答の <c>host</c>)。</summary>
    public static class OperationHosts
    {
        /// <summary>呼び出したプロセス(zen.exe)の中。</summary>
        public const string Headless = "headless";
        /// <summary>実行中のエディタ(編集セッションの持ち主)。</summary>
        public const string Editor = "editor";
    }

    /// <summary>失敗。<paramref name="Hint"/> = 次に何を試すか(AgentOperations.md §1)。</summary>
    public sealed record OperationError(OperationErrorKind Kind, string Message, string? Type = null, int ExitCode = OperationExitCode.Failure, string? Hint = null);

    /// <summary>1 回の実行結果(成功=Result、失敗=Error)+診断。すべての入口がこれを自分の形式に変換する。</summary>
    public sealed class OperationOutcome
    {
        private OperationOutcome(OperationDescriptor descriptor, object? result, OperationError? error, IReadOnlyList<OperationDiagnostic> diagnostics)
        {
            Descriptor = descriptor;
            Result = result;
            Error = error;
            Diagnostics = diagnostics;
        }

        public OperationDescriptor Descriptor { get; }
        public object? Result { get; }
        public OperationError? Error { get; }
        public IReadOnlyList<OperationDiagnostic> Diagnostics { get; }

        /// <summary>
        /// 実行したホスト(<see cref="OperationHosts"/>)。振り分け(zen.exe)が付ける。null = 振り分けを通っていない
        /// (ホスト自身が作った outcome)。同じ op でもエディタの有無で実行者が変わるので、応答で必ず分かるようにする(Operations.md §3.1)。
        /// </summary>
        public string? Host { get; private init; }

        public bool Ok => Error == null;

        public int ExitCode => Error?.ExitCode ?? OperationExitCode.Success;

        /// <summary>実行したホストを付けた写し。</summary>
        public OperationOutcome WithHost(string host) => new(Descriptor, Result, Error, Diagnostics) { Host = host };

        /// <summary>診断を末尾に足した写し(振り分けが注意を足す)。</summary>
        public OperationOutcome WithDiagnostic(OperationDiagnostic diagnostic)
        {
            var diagnostics = new List<OperationDiagnostic>(Diagnostics) { diagnostic };
            return new OperationOutcome(Descriptor, Result, Error, diagnostics) { Host = Host };
        }

        public static OperationOutcome Success(OperationDescriptor descriptor, object? result, IReadOnlyList<OperationDiagnostic> diagnostics)
            => new(descriptor, result, null, diagnostics);

        public static OperationOutcome Failure(OperationDescriptor descriptor, OperationError error, IReadOnlyList<OperationDiagnostic>? diagnostics = null)
            => new(descriptor, null, error, diagnostics ?? Array.Empty<OperationDiagnostic>());

        /// <summary>例外から失敗を作る(<see cref="OperationException"/> は利用者向け、それ以外は型名付き)。</summary>
        public static OperationOutcome FromException(OperationDescriptor descriptor, Exception exception, IReadOnlyList<OperationDiagnostic> diagnostics)
        {
            OperationError error = exception switch
            {
                OperationException op => new OperationError(
                    op.ExitCode == OperationExitCode.InvalidArguments ? OperationErrorKind.InvalidArguments : OperationErrorKind.Failed,
                    op.Message, nameof(OperationException), op.ExitCode, op.Hint),
                OperationCanceledException => new OperationError(OperationErrorKind.Cancelled, "Operation was cancelled.", nameof(OperationCanceledException)),
                _ => new OperationError(OperationErrorKind.Failed, exception.Message, exception.GetType().Name),
            };
            return new OperationOutcome(descriptor, null, error, diagnostics);
        }
    }
}
