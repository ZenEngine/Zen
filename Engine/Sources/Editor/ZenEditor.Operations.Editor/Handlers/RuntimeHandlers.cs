using System;
using System.Collections.Concurrent;
using System.IO;
using System.Threading;
using System.Threading.Tasks;
using ZenEditor.Core;
using ZenEditor.Generated.Cpp;
using ZenEditor.Ipc;
using ZenEditor.Operations.Contracts;

namespace ZenEditor.Operations.Editor.Handlers
{
    /// <summary>
    /// ランタイムへの要求/応答相関(requestId)。EditorLink は 1 型 1 ハンドラなので、応答 Reader の購読は
    /// このシングルトンが 1 回だけ行い、pending を requestId で解決する。切断時は pending を全部失敗させる。
    /// 宛先は操作対象(シェルフで選んだランタイム。Docs/Design/RuntimeTargets.md §8)。応答は全ターゲットから受ける
    /// (requestId はこのエディタ内で一意なので取り違えない)。
    /// </summary>
    public sealed class RuntimeRequestBridge : IDisposable
    {
        private readonly RuntimeChannel _channel;
        private readonly ConcurrentDictionary<ulong, TaskCompletionSource<ConsoleCommandResultMsgReader>> _console = new();
        private readonly ConcurrentDictionary<ulong, TaskCompletionSource<ViewportCaptureReadyMsgReader>> _captures = new();
        private readonly ConcurrentDictionary<ulong, TaskCompletionSource<RuntimeOperationResult>> _operations = new();
        private long _nextId;

        public RuntimeRequestBridge(RuntimeChannel channel)
        {
            _channel = channel;
            _channel.OnTarget<ConsoleCommandResultMsgReader>((_, m) => Complete(_console, m.RequestId, m));
            _channel.OnTarget<ViewportCaptureReadyMsgReader>((_, m) => Complete(_captures, m.RequestId, m));
            _channel.OnTarget<RuntimeOperationResultMsgReader>((_, m) =>
                Complete(_operations, m.RequestId, new RuntimeOperationResult(m.Ok != 0, m.ResultJson, m.Error)));
        }

        /// <summary>
        /// operation をランタイムへ委譲し、応答(ok / result JSON / error)を待つ(Docs/Design/GameVerificationLoop.md §7.1)。
        /// ランタイムはフレーム先頭で要求を取り出し、tick を待つものは完了したフレームの終わりで返す。
        /// </summary>
        public async Task<RuntimeOperationResult> ExecuteRuntimeOperationAsync(string name, string paramsJson, CancellationToken ct)
        {
            ulong id = NextRequestId();
            var tcs = new TaskCompletionSource<RuntimeOperationResult>(TaskCreationOptions.RunContinuationsAsynchronously);
            _operations[id] = tcs;
            try
            {
                await _channel.SendRuntimeOperationAsync(_channel.OperationTarget, id, name, paramsJson).ConfigureAwait(false);
                using CancellationTokenRegistration reg = ct.Register(() => tcs.TrySetCanceled(ct));
                return await tcs.Task.ConfigureAwait(false);
            }
            finally
            {
                _operations.TryRemove(id, out _);
            }
        }

        /// <summary>コンソール/メインビューポートのキャプチャの宛先(操作対象。無ければ null = 未接続)。</summary>
        public RuntimeTarget? OperationTarget => _channel.OperationTarget;

        /// <summary>
        /// キャプチャの宛先。シーンペイン(sessionId != 0)とアセットプレビュー窓は編集ビューポートにしか無いので固定、
        /// メインビューポートは操作対象。
        /// </summary>
        public RuntimeTarget? CaptureTarget(ulong sessionId, bool assetPreview) =>
            assetPreview || sessionId != 0 ? _channel.EditorViewportTarget : _channel.OperationTarget;

        public ulong NextRequestId() => (ulong)Interlocked.Increment(ref _nextId);

        public async Task<ConsoleCommandResultMsgReader> ExecuteConsoleAsync(string line, CancellationToken ct)
        {
            ulong id = NextRequestId();
            var tcs = new TaskCompletionSource<ConsoleCommandResultMsgReader>(TaskCreationOptions.RunContinuationsAsynchronously);
            _console[id] = tcs;
            try
            {
                await _channel.SendConsoleCommandAsync(_channel.OperationTarget, line, id).ConfigureAwait(false);
                using CancellationTokenRegistration reg = ct.Register(() => tcs.TrySetCanceled(ct));
                return await tcs.Task.ConfigureAwait(false);
            }
            finally
            {
                _console.TryRemove(id, out _);
            }
        }

        public async Task<ViewportCaptureReadyMsgReader> CaptureViewportAsync(ulong sessionId, uint maxWidth, uint maxHeight, CancellationToken ct,
            bool assetPreview = false)
        {
            ulong id = NextRequestId();
            var tcs = new TaskCompletionSource<ViewportCaptureReadyMsgReader>(TaskCreationOptions.RunContinuationsAsynchronously);
            _captures[id] = tcs;
            try
            {
                await _channel.SendCaptureViewportAsync(CaptureTarget(sessionId, assetPreview), id, sessionId, maxWidth,
                    maxHeight, assetPreview).ConfigureAwait(false);
                using CancellationTokenRegistration reg = ct.Register(() => tcs.TrySetCanceled(ct));
                return await tcs.Task.ConfigureAwait(false);
            }
            finally
            {
                _captures.TryRemove(id, out _);
            }
        }

        private static void Complete<T>(ConcurrentDictionary<ulong, TaskCompletionSource<T>> pending, ulong id, T message)
        {
            if (pending.TryRemove(id, out TaskCompletionSource<T>? tcs))
            {
                tcs.TrySetResult(message);
            }
        }

        public void Dispose()
        {
            _channel.OffTarget<ConsoleCommandResultMsgReader>();
            _channel.OffTarget<ViewportCaptureReadyMsgReader>();
            _channel.OffTarget<RuntimeOperationResultMsgReader>();
        }
    }

    /// <summary>ランタイムへ委譲した operation の応答(RuntimeOperationResultMsg)。</summary>
    public sealed record RuntimeOperationResult(bool Ok, string ResultJson, string Error);

    /// <summary><c>console.exec</c> — requestId 相関でランタイムの結果文字列を返す(ログ差分に頼らない)。</summary>
    internal sealed class ConsoleExecHandler(RuntimeRequestBridge bridge)
        : IOperationHandler<ConsoleExecRequest, ConsoleExecResponse>
    {
        public async Task<ConsoleExecResponse> HandleAsync(ConsoleExecRequest request, OperationContext context)
        {
            if (bridge.OperationTarget is not { IsConnected: true })
            {
                throw new OperationException(bridge.OperationTarget == null
                    ? "The runtime is not running (no embedded viewport)."
                    : $"The selected runtime target '{bridge.OperationTarget.DisplayName}' is disconnected.",
                    OperationExitCode.EditorNotConnected);
            }
            if (string.IsNullOrWhiteSpace(request.Line))
            {
                throw new OperationException("Console line is empty.", OperationExitCode.InvalidArguments);
            }
            ConsoleCommandResultMsgReader result = await bridge.ExecuteConsoleAsync(request.Line, context.Cancellation);
            return new ConsoleExecResponse(request.Line, result.Ok != 0, result.Text);
        }
    }

    /// <summary><c>viewport.screenshot</c> — ランタイムで PNG 化された絵を受け取り、ファイルへ保存して返す。</summary>
    internal sealed class ViewportScreenshotHandler(RuntimeRequestBridge bridge)
        : IOperationHandler<ViewportScreenshotRequest, ViewportScreenshotResponse>
    {
        public async Task<ViewportScreenshotResponse> HandleAsync(ViewportScreenshotRequest request, OperationContext context)
        {
            bool previewRequested = request.Preview is not null;
            RuntimeTarget? target = bridge.CaptureTarget(previewRequested ? (ulong)request.Preview!.Value : (ulong)request.View,
                previewRequested);
            if (target is not { IsConnected: true })
            {
                throw new OperationException(target == null
                    ? "The runtime is not running (no embedded viewport)."
                    : $"The selected runtime target '{target.DisplayName}' is disconnected.",
                    OperationExitCode.EditorNotConnected);
            }
            uint maxW = (uint)Math.Clamp(request.MaxWidth, 64, 1920);
            uint maxH = (uint)Math.Clamp(request.MaxHeight, 64, 1080);
            if (request.View < 0)
            {
                throw new OperationException("--view must be 0 (main) or a scene pane id.", OperationExitCode.InvalidArguments);
            }
            bool preview = request.Preview is not null;
            ulong session = preview ? (ulong)request.Preview!.Value : (ulong)request.View;
            ViewportCaptureReadyMsgReader ready = await bridge.CaptureViewportAsync(session, maxW, maxH, context.Cancellation, preview);
            if (ready.Ok == 0)
            {
                throw new OperationException("The runtime could not capture the viewport: " + ready.Error);
            }
            byte[] png = ready.Png;

            string path = request.Out ?? Path.Combine(EditorPaths.SavedSubDir("ScreenShots"), $"viewport_{DateTime.Now:yyyyMMdd_HHmmss_fff}.png");
            Directory.CreateDirectory(Path.GetDirectoryName(Path.GetFullPath(path))!);
            await File.WriteAllBytesAsync(path, png, context.Cancellation);
            return new ViewportScreenshotResponse(preview ? (long)session : request.View, PathHelper.Normalize(Path.GetFullPath(path)), (int)ready.Width, (int)ready.Height, png.LongLength)
            {
                ImageBytes = png,
            };
        }
    }
}
