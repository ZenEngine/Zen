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
using ZenEditor.Operations.Hosting;

namespace ZenEditor.Operations.JsonRpc
{
    /// <summary>
    /// エディタ内の JSON-RPC サーバー(loopback TCP・行区切り・token 認証)。operation の実行は
    /// <see cref="OperationInvoker"/> に委ね、ここはプロトコルと接続の規律(上限・in-flight・cancel)だけを持つ。
    /// 正典は Docs/Design/Operations.md §4。
    /// </summary>
    public sealed class OperationServer : IAsyncDisposable
    {
        private readonly OperationCatalog _catalog;
        private readonly OperationInvoker _invoker;
        private readonly string _token;
        private readonly CancellationTokenSource _cts = new();
        private readonly ConcurrentDictionary<Guid, Task> _connections = new();
        private TcpListener? _listener;

        public OperationServer(OperationCatalog catalog, OperationInvoker invoker, string token)
        {
            _catalog = catalog;
            _invoker = invoker;
            _token = token;
        }

        /// <summary>bind されたポート(未起動なら 0)。</summary>
        public int Port => (_listener?.LocalEndpoint as IPEndPoint)?.Port ?? 0;

        /// <summary>診断ログ(接続・切断・拒否)。ホストが ILogService へ流す。</summary>
        public event Action<string>? Trace;

        public void Start(int port = 0)
        {
            _listener = new TcpListener(IPAddress.Loopback, port);
            _listener.Start();
            _ = AcceptLoopAsync(_cts.Token);
        }

        private async Task AcceptLoopAsync(CancellationToken ct)
        {
            while (!ct.IsCancellationRequested && _listener != null)
            {
                TcpClient client;
                try
                {
                    client = await _listener.AcceptTcpClientAsync(ct).ConfigureAwait(false);
                }
                catch
                {
                    break;
                }
                if (_connections.Count >= JsonRpcLimits.MaxConnections)
                {
                    Trace?.Invoke("connection refused: too many connections");
                    client.Dispose();
                    continue;
                }
                var id = Guid.NewGuid();
                _connections[id] = RunConnectionAsync(client, ct).ContinueWith(_ => _connections.TryRemove(id, out Task? _), TaskScheduler.Default);
            }
        }

        private async Task RunConnectionAsync(TcpClient client, CancellationToken ct)
        {
            using var connection = new Connection(this, new LineTransport(client.GetStream()));
            try
            {
                await connection.RunAsync(ct).ConfigureAwait(false);
            }
            catch (Exception ex) when (ex is not OperationCanceledException)
            {
                Trace?.Invoke("connection closed: " + ex.Message);
            }
            finally
            {
                client.Dispose();
            }
        }

        public async ValueTask DisposeAsync()
        {
            _cts.Cancel();
            _listener?.Stop();
            try
            {
                await Task.WhenAll(_connections.Values.ToArray()).ConfigureAwait(false);
            }
            catch
            {
                // 切断時の例外は無視。
            }
            _cts.Dispose();
        }

        private sealed class Connection : IDisposable
        {
            private readonly OperationServer _server;
            private readonly LineTransport _transport;
            private readonly ConcurrentDictionary<string, CancellationTokenSource> _inFlight = new();
            private bool _authenticated;

            public Connection(OperationServer server, LineTransport transport)
            {
                _server = server;
                _transport = transport;
            }

            public async Task RunAsync(CancellationToken ct)
            {
                while (!ct.IsCancellationRequested)
                {
                    string? line;
                    try
                    {
                        line = await _transport.ReadLineAsync(ct).ConfigureAwait(false);
                    }
                    catch (MessageTooLargeException)
                    {
                        _server.Trace?.Invoke("connection closed: message too large");
                        return;
                    }
                    if (line == null)
                    {
                        return; // 切断。
                    }
                    if (line.Length == 0)
                    {
                        continue;
                    }
                    if (!await HandleLineAsync(line, ct).ConfigureAwait(false))
                    {
                        return; // 認証失敗 → 即切断。
                    }
                }
            }

            /// <returns>false なら接続を閉じる。</returns>
            private async Task<bool> HandleLineAsync(string line, CancellationToken ct)
            {
                JsonObject? request;
                try
                {
                    request = JsonNode.Parse(line) as JsonObject;
                }
                catch (JsonException)
                {
                    await ReplyAsync(JsonRpcCodec.Error(null, JsonRpcError.ParseError, "Parse error"), ct).ConfigureAwait(false);
                    return _authenticated;
                }
                if (request == null || request["jsonrpc"]?.GetValue<string>() != "2.0" || request["method"] is not JsonValue methodNode)
                {
                    await ReplyAsync(JsonRpcCodec.Error(request?["id"], JsonRpcError.InvalidRequest, "Invalid Request"), ct).ConfigureAwait(false);
                    return _authenticated;
                }
                string method = methodNode.GetValue<string>();
                JsonNode? id = request["id"];
                JsonNode? @params = request["params"];

                if (!_authenticated)
                {
                    if (method != JsonRpcMethods.Auth || @params?["token"]?.GetValue<string>() != _server._token)
                    {
                        _server.Trace?.Invoke("connection closed: authentication failed");
                        return false;
                    }
                    _authenticated = true;
                    await ReplyAsync(JsonRpcCodec.Result(id, new JsonObject { ["ok"] = true }), ct).ConfigureAwait(false);
                    return true;
                }

                switch (method)
                {
                    case JsonRpcMethods.Auth:
                        await ReplyAsync(JsonRpcCodec.Result(id, new JsonObject { ["ok"] = true }), ct).ConfigureAwait(false);
                        return true;
                    case JsonRpcMethods.ListOperations:
                        await ReplyAsync(JsonRpcCodec.Result(id,
                            new JsonArray(_server._catalog.All.Select(d => (JsonNode?)JsonRpcCodec.DescribeOperation(d)).ToArray())), ct).ConfigureAwait(false);
                        return true;
                    case JsonRpcMethods.CancelRequest:
                        if (_inFlight.TryGetValue(JsonRpcCodec.IdKey(@params?["id"]), out CancellationTokenSource? cts))
                        {
                            cts.Cancel();
                        }
                        if (id != null)
                        {
                            await ReplyAsync(JsonRpcCodec.Result(id, null), ct).ConfigureAwait(false);
                        }
                        return true;
                }

                if (!_server._catalog.TryGet(method, out OperationDescriptor descriptor))
                {
                    await ReplyAsync(JsonRpcCodec.Error(id, JsonRpcError.MethodNotFound, $"Method not found: {method}"), ct).ConfigureAwait(false);
                    return true;
                }
                if (_inFlight.Count >= JsonRpcLimits.MaxInFlightPerConnection)
                {
                    await ReplyAsync(JsonRpcCodec.Error(id, JsonRpcError.TooManyRequests, "Too many in-flight requests"), ct).ConfigureAwait(false);
                    return true;
                }
                string key = JsonRpcCodec.IdKey(id);
                var requestCts = CancellationTokenSource.CreateLinkedTokenSource(ct);
                if (id != null && !_inFlight.TryAdd(key, requestCts))
                {
                    requestCts.Dispose();
                    await ReplyAsync(JsonRpcCodec.Error(id, JsonRpcError.InvalidRequest, $"Duplicate request id: {key}"), ct).ConfigureAwait(false);
                    return true;
                }

                object request0;
                try
                {
                    request0 = JsonSerializer.Deserialize(@params ?? new JsonObject(), descriptor.RequestType, OperationSchema.Json)
                        ?? throw new JsonException("null params");
                }
                catch (JsonException ex)
                {
                    _inFlight.TryRemove(key, out _);
                    requestCts.Dispose();
                    await ReplyAsync(JsonRpcCodec.Error(id, JsonRpcError.InvalidParams, "Invalid params: " + ex.Message), ct).ConfigureAwait(false);
                    return true;
                }

                // 要求は並列に処理し、応答順序は保証しない(id で相関)。
                _ = Task.Run(async () =>
                {
                    try
                    {
                        OperationOutcome outcome = await _server._invoker.InvokeAsync(descriptor, request0, requestCts.Token).ConfigureAwait(false);
                        if (id != null)
                        {
                            await ReplyAsync(JsonRpcCodec.FromOutcome(id, outcome), ct).ConfigureAwait(false);
                        }
                    }
                    catch (Exception ex) when (ex is not OperationCanceledException)
                    {
                        _server.Trace?.Invoke($"request {key} failed: {ex.Message}");
                    }
                    finally
                    {
                        _inFlight.TryRemove(key, out _);
                        requestCts.Dispose();
                    }
                }, CancellationToken.None);
                return true;
            }

            private Task ReplyAsync(JsonNode message, CancellationToken ct) => _transport.WriteAsync(message, ct);

            public void Dispose()
            {
                foreach (CancellationTokenSource cts in _inFlight.Values)
                {
                    try
                    {
                        cts.Cancel();
                    }
                    catch (ObjectDisposedException)
                    {
                    }
                }
                _transport.Dispose();
            }
        }
    }
}
