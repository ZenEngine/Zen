using System;
using System.Collections.Concurrent;
using System.Collections.Generic;
using System.Linq;
using System.Net;
using System.Net.Sockets;
using System.Text.Json;
using System.Text.Json.Nodes;
using System.Threading;
using System.Threading.Tasks;

namespace ZenEditor.Operations.JsonRpc
{
    /// <summary>
    /// <see cref="OperationServer"/> へのクライアント(zen.exe / MCP が使う)。接続→認証→要求/応答の相関。
    /// operation 単位の呼び出しは <see cref="InvokeAsync"/>(descriptor から request/response の型を知る)。
    /// </summary>
    public sealed class OperationClient : IAsyncDisposable
    {
        private readonly TcpClient _client;
        private readonly LineTransport _transport;
        private readonly ConcurrentDictionary<string, TaskCompletionSource<JsonObject>> _pending = new();
        private readonly CancellationTokenSource _cts = new();
        private long _nextId;

        private OperationClient(TcpClient client)
        {
            _client = client;
            _transport = new LineTransport(client.GetStream());
            _ = ReadLoopAsync(_cts.Token);
        }

        /// <summary>接続して認証まで済ませる。認証失敗はサーバーが切断するので <see cref="JsonRpcException"/>。</summary>
        public static async Task<OperationClient> ConnectAsync(int port, string token, CancellationToken ct = default)
        {
            var tcp = new TcpClient();
            await tcp.ConnectAsync(IPAddress.Loopback, port, ct).ConfigureAwait(false);
            var client = new OperationClient(tcp);
            try
            {
                await client.CallAsync(JsonRpcMethods.Auth, new JsonObject { ["token"] = token }, ct).ConfigureAwait(false);
            }
            catch
            {
                await client.DisposeAsync().ConfigureAwait(false);
                throw;
            }
            return client;
        }

        /// <summary>生の呼び出し。エラー応答は <see cref="JsonRpcException"/>、切断は <see cref="InvalidOperationException"/>。</summary>
        public async Task<JsonNode?> CallAsync(string method, JsonNode? @params, CancellationToken ct = default)
        {
            JsonObject response = await SendAsync(method, @params, ct).ConfigureAwait(false);
            if (response["error"] is JsonObject error)
            {
                throw new JsonRpcException(error["code"]?.GetValue<int>() ?? JsonRpcError.OperationFailed,
                    error["message"]?.GetValue<string>() ?? "error", error["data"]);
            }
            return response["result"];
        }

        /// <summary>operation を呼び、応答を <see cref="OperationOutcome"/> に戻す(CLI/MCP の dispatcher 用)。</summary>
        public async Task<OperationOutcome> InvokeAsync(OperationDescriptor descriptor, object request, CancellationToken ct = default)
        {
            JsonNode? @params = JsonSerializer.SerializeToNode(request, descriptor.RequestType, OperationSchema.Json);
            JsonObject response;
            try
            {
                response = await SendAsync(descriptor.Name, @params, ct).ConfigureAwait(false);
            }
            catch (InvalidOperationException ex)
            {
                return OperationOutcome.Failure(descriptor, new OperationError(OperationErrorKind.NotConnected, ex.Message,
                    ExitCode: OperationExitCode.EditorNotConnected));
            }
            return JsonRpcCodec.ToOutcome(descriptor, response);
        }

        public async Task<IReadOnlyList<JsonObject>> ListOperationsAsync(CancellationToken ct = default)
        {
            JsonNode? result = await CallAsync(JsonRpcMethods.ListOperations, null, ct).ConfigureAwait(false);
            return result is JsonArray array ? array.OfType<JsonObject>().ToArray() : Array.Empty<JsonObject>();
        }

        /// <summary>in-flight 要求の協調キャンセル(通知)。</summary>
        public Task CancelAsync(JsonNode id, CancellationToken ct = default) =>
            _transport.WriteAsync(JsonRpcCodec.Request(null, JsonRpcMethods.CancelRequest, new JsonObject { ["id"] = id.DeepClone() }), ct);

        private async Task<JsonObject> SendAsync(string method, JsonNode? @params, CancellationToken ct)
        {
            long id = Interlocked.Increment(ref _nextId);
            JsonNode idNode = JsonValue.Create(id);
            var tcs = new TaskCompletionSource<JsonObject>(TaskCreationOptions.RunContinuationsAsynchronously);
            _pending[JsonRpcCodec.IdKey(idNode)] = tcs;
            try
            {
                await _transport.WriteAsync(JsonRpcCodec.Request(idNode, method, @params), ct).ConfigureAwait(false);
            }
            catch (OperationCanceledException) when (ct.IsCancellationRequested)
            {
                // 送る前(書き込みの順番待ち中)に取り消された = 要求はサーバーへ出ていない。接続断ではない。
                _pending.TryRemove(JsonRpcCodec.IdKey(idNode), out _);
                throw;
            }
            catch (Exception ex)
            {
                _pending.TryRemove(JsonRpcCodec.IdKey(idNode), out _);
                throw new InvalidOperationException("Connection to the editor was lost: " + ex.Message, ex);
            }
            using CancellationTokenRegistration reg = ct.Register(() =>
            {
                _ = CancelAsync(idNode);
                tcs.TrySetCanceled(ct);
            });
            return await tcs.Task.ConfigureAwait(false);
        }

        private async Task ReadLoopAsync(CancellationToken ct)
        {
            try
            {
                while (!ct.IsCancellationRequested)
                {
                    string? line = await _transport.ReadLineAsync(ct).ConfigureAwait(false);
                    if (line == null)
                    {
                        break;
                    }
                    if (JsonNode.Parse(line) is JsonObject message && message.ContainsKey("id")
                        && _pending.TryRemove(JsonRpcCodec.IdKey(message["id"]), out TaskCompletionSource<JsonObject>? tcs))
                    {
                        tcs.TrySetResult(message);
                    }
                }
            }
            catch
            {
                // 切断。
            }
            foreach (TaskCompletionSource<JsonObject> tcs in _pending.Values)
            {
                tcs.TrySetException(new InvalidOperationException("Connection to the editor was closed."));
            }
            _pending.Clear();
        }

        public ValueTask DisposeAsync()
        {
            _cts.Cancel();
            _transport.Dispose();
            _client.Dispose();
            _cts.Dispose();
            return ValueTask.CompletedTask;
        }
    }
}
