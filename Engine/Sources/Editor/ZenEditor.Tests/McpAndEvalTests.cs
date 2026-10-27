using System;
using System.Collections.Generic;
using System.IO;
using System.IO.Pipes;
using System.Text;
using System.Text.Json.Nodes;
using System.Threading;
using System.Threading.Tasks;
using Microsoft.Extensions.DependencyInjection;
using Xunit;
using ZenEditor.CLI;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.Operations;
using ZenEditor.Operations.Eval;
using ZenEditor.Operations.Hosting;
using ZenEditor.UI;

namespace ZenEditor.Tests
{
    /// <summary>Step 4(MCP アダプタ)と Step 7(eval セッション)のテスト。MCP は実プロトコルをパイプ越しに流す dogfood。</summary>
    public class McpAndEvalTests
    {
        //--- MCP: initialize → tools/list → tools/call を生の JSON-RPC で ---

        [Fact]
        public async Task Mcp_ListsOperationsAsTools_AndCallsThroughDispatcher()
        {
            var services = new ServiceCollection();
            services.AddOperationHandler<OperationsTests.EchoRequest, OperationsTests.EchoResponse, OperationsTests.EchoHandler>();
            ServiceProvider provider = services.BuildServiceProvider();
            var invoker = new OperationInvoker(provider);
            OperationCatalog catalog = OperationCatalog.From(typeof(OperationsTests).Assembly);

            // クライアント→サーバー(stdin)とサーバー→クライアント(stdout)の 2 本のパイプ。
            var toServer = new AnonymousPipeServerStream(PipeDirection.Out);
            var serverIn = new AnonymousPipeClientStream(PipeDirection.In, toServer.ClientSafePipeHandle);
            var fromServer = new AnonymousPipeServerStream(PipeDirection.In);
            var serverOut = new AnonymousPipeClientStream(PipeDirection.Out, fromServer.ClientSafePipeHandle);
            using var cts = new CancellationTokenSource(TimeSpan.FromSeconds(30));

            Task<int> server = McpAdapter.RunAsync(catalog, (d, r) => invoker.InvokeAsync(d, r), serverIn, serverOut, cts.Token);
            var writer = new StreamWriter(toServer, new UTF8Encoding(false)) { AutoFlush = true };
            var reader = new StreamReader(fromServer, Encoding.UTF8);

            async Task<JsonObject> Call(string json)
            {
                await writer.WriteLineAsync(json);
                string? line;
                do
                {
                    line = await reader.ReadLineAsync(cts.Token);
                    Assert.NotNull(line);
                }
                while (!line!.Contains("\"id\"")); // 通知は読み飛ばす
                return (JsonObject)JsonNode.Parse(line)!;
            }

            JsonObject init = await Call("{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"initialize\",\"params\":{\"protocolVersion\":\"2025-06-18\",\"capabilities\":{},\"clientInfo\":{\"name\":\"test\",\"version\":\"0\"}}}");
            Assert.Equal("zen", (string)init["result"]!["serverInfo"]!["name"]!);
            await writer.WriteLineAsync("{\"jsonrpc\":\"2.0\",\"method\":\"notifications/initialized\"}");

            JsonObject list = await Call("{\"jsonrpc\":\"2.0\",\"id\":2,\"method\":\"tools/list\"}");
            var tools = (JsonArray)list["result"]!["tools"]!;
            JsonNode echo = Assert.Single(tools, t => (string)t!["name"]! == "test_echo")!;
            Assert.True((bool)echo["annotations"]!["readOnlyHint"]!);
            Assert.NotNull(echo["inputSchema"]!["properties"]!["text"]);
            JsonNode gated = Assert.Single(tools, t => (string)t!["name"]! == "test_gated")!;
            Assert.Contains("requires capability: eval", (string)gated["description"]!);

            JsonObject call = await Call("{\"jsonrpc\":\"2.0\",\"id\":3,\"method\":\"tools/call\",\"params\":{\"name\":\"test_echo\",\"arguments\":{\"text\":\"mcp!\"}}}");
            JsonNode result = call["result"]!;
            Assert.Null(result["isError"] is { } e ? (bool?)e.GetValue<bool>() == true ? true : null : null);
            Assert.Equal("mcp!", (string)result["structuredContent"]!["text"]!);
            Assert.Contains(((JsonArray)result["content"]!), c => ((string)c!["text"]!).Contains("echo: mcp!"));

            JsonObject fail = await Call("{\"jsonrpc\":\"2.0\",\"id\":4,\"method\":\"tools/call\",\"params\":{\"name\":\"test_echo\",\"arguments\":{\"fail\":true}}}");
            Assert.True((bool)fail["result"]!["isError"]!);

            JsonObject missing = await Call("{\"jsonrpc\":\"2.0\",\"id\":5,\"method\":\"tools/call\",\"params\":{\"name\":\"test_gated\",\"arguments\":{}}}");
            Assert.True((bool)missing["result"]!["isError"]!); // capability 無し → isError(例外ではない)

            toServer.Dispose();
            cts.Cancel();
            try
            {
                await server;
            }
            catch (OperationCanceledException)
            {
            }
        }

        //--- eval: セッション継続 / コンパイルエラー / timeout → dead ---

        private static EvalSessionManager Manager()
        {
            var log = new LogService();
            var api = new EditorApi(log, new NullAssets(), new NullScenes(), new SelectionService(), new CommandRegistry());
            return new EvalSessionManager(() => api, ui: null);
        }

        [Fact]
        public async Task Eval_KeepsStateWithinSession_AndReturnsValue()
        {
            using EvalSessionManager sessions = Manager();
            EvalSessionManager.EvalResult a = await sessions.EvaluateAsync("s", "var x = 20; x + 1", TimeSpan.FromSeconds(30), CancellationToken.None);
            Assert.Equal(21, Assert.IsType<int>(a.Value));

            EvalSessionManager.EvalResult b = await sessions.EvaluateAsync("s", "Api.Print(\"hi\"); x * 2", TimeSpan.FromSeconds(30), CancellationToken.None);
            Assert.Equal(40, Assert.IsType<int>(b.Value));
            Assert.Equal("hi" + Environment.NewLine, b.Output);

            // 別セッションは別スコープ。
            OperationException ex = await Assert.ThrowsAsync<OperationException>(() =>
                sessions.EvaluateAsync("t", "x", TimeSpan.FromSeconds(30), CancellationToken.None));
            Assert.Equal(OperationExitCode.EvalException, ex.ExitCode);
            Assert.Contains("compile error", ex.Message);
        }

        [Fact]
        public async Task Eval_Timeout_MarksSessionDead_ButOthersKeepWorking()
        {
            using EvalSessionManager sessions = Manager();
            await sessions.EvaluateAsync("hang", "1", TimeSpan.FromSeconds(30), CancellationToken.None); // コンパイル暖機
            // 2 回目の継続はコンパイルに 1〜2 秒かかることがある(その間の timeout は協調キャンセル=セッション生存)。
            // ここでは実行中(Sleep)に timeout させたいので、コンパイルを確実に越える timeout にする。
            OperationException timeout = await Assert.ThrowsAsync<OperationException>(() =>
                sessions.EvaluateAsync("hang", "System.Threading.Thread.Sleep(60000); 1", TimeSpan.FromSeconds(4), CancellationToken.None));
            Assert.Equal(OperationExitCode.Timeout, timeout.ExitCode);
            Assert.Equal(1, sessions.AbandonedThreads);

            OperationException dead = await Assert.ThrowsAsync<OperationException>(() =>
                sessions.EvaluateAsync("hang", "1", TimeSpan.FromSeconds(5), CancellationToken.None));
            Assert.Contains("dead", dead.Message);

            EvalSessionManager.EvalResult ok = await sessions.EvaluateAsync("fresh", "2 + 2", TimeSpan.FromSeconds(30), CancellationToken.None);
            Assert.Equal(4, ok.Value);
        }

        private sealed class NullAssets : IAssetRegistry
        {
            public IEnumerable<AssetRecord> Enumerate() => Array.Empty<AssetRecord>();
            public bool TryGetAsset(string virtualPath, out AssetRecord record) { record = default; return false; }
            public bool TryGetAsset(AssetId id, out AssetRecord record) { record = default; return false; }
        }

        private sealed class NullScenes : ISceneService
        {
            public LevelAsset? ActiveScene => null;
            public EntityDocument? ActiveDocument => null;
            public AssetId ActiveSceneId => default;
            public Task<bool> OpenSceneAsync(AssetId scene, CancellationToken cancellationToken = default) => Task.FromResult(false);
            public System.Threading.Tasks.Task<ZenEditor.Core.Assets.EntityDocument?> PrepareSceneAsync(AssetId scene, System.Threading.CancellationToken cancellationToken = default) => throw new System.NotSupportedException();
            public void ActivateScene(ZenEditor.Core.Assets.EntityDocument document, AssetId scene) => throw new System.NotSupportedException();
            public event Action? ActiveSceneChanged { add { } remove { } }
            public event Action? SceneContentChanged { add { } remove { } }
            public event Action<SceneChangeBatch>? Edited { add { } remove { } }
            public void NewEmptyScene(string name) { }
            public Task<string?> SaveActiveSceneAsAsync(string targetFolderVirtual, string baseName) => Task.FromResult<string?>(null);
            public void NotifyContentChanged() { }
        }
    }
}
