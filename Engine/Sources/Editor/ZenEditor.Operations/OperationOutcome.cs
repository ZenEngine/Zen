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

        public bool Ok => Error == null;

        public int ExitCode => Error?.ExitCode ?? OperationExitCode.Success;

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
