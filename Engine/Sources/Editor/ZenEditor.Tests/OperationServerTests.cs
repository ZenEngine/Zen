using System;
using System.Collections.Generic;
using System.IO;
using System.Net;
using System.Net.Sockets;
using System.Text;
using System.Text.Json.Nodes;
using System.Threading;
using System.Threading.Tasks;
using Microsoft.Extensions.DependencyInjection;
using Xunit;
using ZenEditor.Operations;
using ZenEditor.Operations.Hosting;
using ZenEditor.Operations.JsonRpc;

namespace ZenEditor.Tests
{
    /// <summary>
    /// Operations 3 層テストの「JSON-RPC 往復」。in-process の <see cref="OperationServer"/> に対して
    /// auth / 往復 / エラーコード / 上限 / cancel / 発見ファイルの契約(Docs/Design/Operations.md §4)を固定する。
    /// </summary>
    public class OperationServerTests : IAsyncLifetime
    {
        private const string Token = "secret-token";
        private OperationServer _server = null!;

        public Task InitializeAsync()
        {
            var services = new ServiceCollection();
            services.AddOperationHandler<OperationsTests.EchoRequest, OperationsTests.EchoResponse, OperationsTests.EchoHandler>();
            ServiceProvider provider = services.BuildServiceProvider();
            OperationCatalog catalog = OperationCatalog.From(typeof(OperationsTests).Assembly);
            _server = new OperationServer(catalog, new OperationInvoker(provider), Token);
            _server.Start();
            return Task.CompletedTask;
        }

        public async Task DisposeAsync() => await _server.DisposeAsync();

        [Fact]
        public async Task Client_Auth_Roundtrip_UnwrapsValueAndDiagnostics()
        {
            await using OperationClient client = await OperationClient.ConnectAsync(_server.Port, Token);
            OperationCatalog catalog = OperationCatalog.From(typeof(OperationsTests).Assembly);
            catalog.TryGet("test.echo", out OperationDescriptor d);

            OperationOutcome outcome = await client.InvokeAsync(d, new OperationsTests.EchoRequest { Text = "ping" });

            Assert.True(outcome.Ok);
            Assert.Equal("ping", Assert.IsType<OperationsTests.EchoResponse>(outcome.Result).Text);
            Assert.Single(outcome.Diagnostics, x => x.Message == "handling ping");
        }

        [Fact]
        public async Task ErrorOutcome_MapsToJsonRpcCode_AndBack()
        {
            await using OperationClient client = await OperationClient.ConnectAsync(_server.Port, Token);
            OperationCatalog catalog = OperationCatalog.From(typeof(OperationsTests).Assembly);
            catalog.TryGet("test.echo", out OperationDescriptor d);

            JsonRpcException ex = await Assert.ThrowsAsync<JsonRpcException>(() =>
                client.CallAsync("test.echo", new JsonObject { ["text"] = "x", ["fail"] = true }));
            Assert.Equal(JsonRpcError.InvalidParams, ex.Code);
            Assert.Equal(2, (int)ex.Data!["exitCode"]!);

            OperationOutcome outcome = await client.InvokeAsync(d, new OperationsTests.EchoRequest { Fail = true });
            Assert.Equal(OperationErrorKind.InvalidArguments, outcome.Error!.Kind);
            Assert.Equal(OperationExitCode.InvalidArguments, outcome.ExitCode);

            OperationOutcome timeout = await client.InvokeAsync(d, new OperationsTests.EchoRequest { DelayMs = 5000 });
            Assert.Equal(OperationErrorKind.Timeout, timeout.Error!.Kind);
            Assert.Equal(OperationExitCode.Timeout, timeout.ExitCode);
        }

        [Fact]
        public async Task WrongToken_IsDisconnected()
        {
            await Assert.ThrowsAnyAsync<Exception>(() => OperationClient.ConnectAsync(_server.Port, "wrong"));
        }

        [Fact]
        public async Task RawProtocol_UnknownMethod_MalformedJson_DuplicateId()
        {
            using var tcp = new TcpClient();
            await tcp.ConnectAsync(IPAddress.Loopback, _server.Port);
            using NetworkStream stream = tcp.GetStream();
            using var reader = new StreamReader(stream, Encoding.UTF8);

            async Task<JsonObject> Send(string line)
            {
                await stream.WriteAsync(Encoding.UTF8.GetBytes(line + "\n"));
                return (JsonObject)JsonNode.Parse((await reader.ReadLineAsync())!)!;
            }

            JsonObject auth = await Send("{\"jsonrpc\":\"2.0\",\"id\":0,\"method\":\"$/auth\",\"params\":{\"token\":\"" + Token + "\"}}");
            Assert.True((bool)auth["result"]!["ok"]!);

            JsonObject unknown = await Send("{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"nope.nothing\"}");
            Assert.Equal(JsonRpcError.MethodNotFound, (int)unknown["error"]!["code"]!);

            JsonObject malformed = await Send("{this is not json");
            Assert.Equal(JsonRpcError.ParseError, (int)malformed["error"]!["code"]!);

            JsonObject notRpc = await Send("{\"id\":5,\"method\":\"x\"}"); // jsonrpc 欠落
            Assert.Equal(JsonRpcError.InvalidRequest, (int)notRpc["error"]!["code"]!);

            JsonObject badParams = await Send("{\"jsonrpc\":\"2.0\",\"id\":6,\"method\":\"test.echo\",\"params\":{\"delayMs\":\"not-a-number\"}}");
            Assert.Equal(JsonRpcError.InvalidParams, (int)badParams["error"]!["code"]!);

            // 同じ id を in-flight 中に再送 → -32600。最初の要求(遅延あり)の応答も後で届く。
            await stream.WriteAsync(Encoding.UTF8.GetBytes("{\"jsonrpc\":\"2.0\",\"id\":7,\"method\":\"test.echo\",\"params\":{\"delayMs\":100}}\n"));
            JsonObject dup = await Send("{\"jsonrpc\":\"2.0\",\"id\":7,\"method\":\"test.echo\"}");
            Assert.Equal(JsonRpcError.InvalidRequest, (int)dup["error"]!["code"]!);
            JsonObject first = (JsonObject)JsonNode.Parse((await reader.ReadLineAsync())!)!;
            Assert.Equal(7, (int)first["id"]!);
            Assert.NotNull(first["result"]);

            JsonObject list = await Send("{\"jsonrpc\":\"2.0\",\"id\":8,\"method\":\"$/listOperations\"}");
            JsonArray ops = (JsonArray)list["result"]!;
            Assert.Contains(ops, o => (string)o!["name"]! == "test.echo" && o["inputSchema"] != null);
        }

        [Fact]
        public async Task Cancel_ProducesCancelledError()
        {
            await using OperationClient client = await OperationClient.ConnectAsync(_server.Port, Token);
            using var cts = new CancellationTokenSource(50);

            await Assert.ThrowsAnyAsync<OperationCanceledException>(() =>
                client.CallAsync("test.echo", new JsonObject { ["delayMs"] = 5000 }, cts.Token));
            // 接続はまだ生きている(キャンセルは要求単位)。
            JsonNode? ok = await client.CallAsync("test.echo", new JsonObject { ["text"] = "after" });
            Assert.Equal("after", (string)ok!["value"]!["text"]!);
        }

        /// <summary>
        /// 送る前に取り消された呼び出しは「キャンセル」で返り(接続断にしない)、接続はそのまま使える。
        /// 以前は書き込み中のキャンセルが接続断(InvalidOperationException)に化け、改行の無い行が残ると次の要求も壊れた
        /// (上の 50 ms のテストが負荷の高いときに時々落ちた原因)。
        /// </summary>
        [Fact]
        public async Task CancelBeforeSend_IsCancellation_AndConnectionStaysUsable()
        {
            await using OperationClient client = await OperationClient.ConnectAsync(_server.Port, Token);
            using var cts = new CancellationTokenSource();
            cts.Cancel();

            await Assert.ThrowsAnyAsync<OperationCanceledException>(() =>
                client.CallAsync("test.echo", new JsonObject { ["text"] = "never" }, cts.Token));
            JsonNode? ok = await client.CallAsync("test.echo", new JsonObject { ["text"] = "after" });
            Assert.Equal("after", (string)ok!["value"]!["text"]!);
        }

        [Fact]
        public async Task OversizedMessage_ClosesConnection()
        {
            using var tcp = new TcpClient();
            await tcp.ConnectAsync(IPAddress.Loopback, _server.Port);
            using NetworkStream stream = tcp.GetStream();
            var chunk = new byte[1024 * 1024];
            Array.Fill(chunk, (byte)'a');
            try
            {
                for (int i = 0; i < 17; i++)
                {
                    await stream.WriteAsync(chunk);
                }
                await stream.WriteAsync(new[] { (byte)'\n' });
                // サーバーが閉じたので read は 0(または例外)。
                int read = await stream.ReadAsync(new byte[16]);
                Assert.Equal(0, read);
            }
            catch (IOException)
            {
                // 途中で RST が返るのも「切断」として合格。
            }
        }

        [Fact]
        public void Discovery_WriteFindDelete_AndStaleRejected()
        {
            string dir = Path.Combine(Path.GetTempPath(), "zen-ops-" + Guid.NewGuid().ToString("N"));
            try
            {
                int pid = Environment.ProcessId;
                var live = new OperationEndpoint(pid, OperationDiscovery.CurrentProcessStartTime(), 12345, "t", DateTimeOffset.UtcNow, "P");
                OperationDiscovery.Write(dir, live);
                Assert.True(File.Exists(OperationDiscovery.FilePath(dir, pid)));
                Assert.Equal(12345, OperationDiscovery.Find(dir)!.Port);
                Assert.Equal(12345, OperationDiscovery.Find(dir, pid)!.Port);
                Assert.Null(OperationDiscovery.Find(dir, pid + 1_000_000));

                // 同じ pid でも起動時刻が違えば PID 再利用とみなして無視する。
                var stale = live with { ProcessStartTime = live.ProcessStartTime.AddHours(-1), Port = 1 };
                OperationDiscovery.Write(dir, stale);
                Assert.Null(OperationDiscovery.Find(dir));

                OperationDiscovery.Delete(dir, pid);
                Assert.False(File.Exists(OperationDiscovery.FilePath(dir, pid)));
                Assert.Empty(Directory.GetFiles(dir, "*.tmp")); // atomic write の残骸なし
            }
            finally
            {
                Directory.Delete(dir, recursive: true);
            }
        }
    }
}
