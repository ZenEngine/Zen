using System;
using System.Collections.Generic;
using System.Linq;
using System.Text.Json;
using System.Text.Json.Nodes;
using System.Threading.Tasks;
using Microsoft.Extensions.DependencyInjection;
using Xunit;
using ZenEditor.CLI;
using ZenEditor.Operations;
using ZenEditor.Operations.Headless;
using ZenEditor.Operations.Hosting;

namespace ZenEditor.Tests
{
    /// <summary>
    /// 振り分け(Docs/Design/Operations.md §3.1): 宛先は「状態の持ち主」で決まり、方針は委譲の手前でも判定され、
    /// 応答に実行したホストが載る。契約側は「アセットを書く op にはエディタでも走るハンドラがある」ことを固定する。
    /// </summary>
    public class OperationRoutingTests
    {
        [Operation("route.write", Description = "writes an asset", Target = OperationTarget.Headless)]
        public sealed record WriteRequest : IOperationRequest<RouteResponse>;

        [Operation("route.bulk", Description = "bulk rewrite in the caller process", Target = OperationTarget.Headless, RunsInCallerProcess = true)]
        public sealed record BulkRequest : IOperationRequest<RouteResponse>;

        [Operation("route.derived", Description = "writes derived data only", Target = OperationTarget.Headless, WritesAssets = false)]
        public sealed record DerivedRequest : IOperationRequest<RouteResponse>;

        [Operation("route.read", Description = "reads", Target = OperationTarget.Headless, ReadOnly = true)]
        public sealed record ReadRequest : IOperationRequest<RouteResponse>;

        [Operation("route.session", Description = "needs the editing session", Target = OperationTarget.Editor)]
        public sealed record SessionRequest : IOperationRequest<RouteResponse>;

        [Operation("route.file", Description = "writes an asset from a local file", Target = OperationTarget.Headless)]
        public sealed record FileRequest : IOperationRequest<RouteResponse>
        {
            [Argument] public string AssetPath { get; init; } = string.Empty;
            [LocalFile] [Option("file")] public string? File { get; init; }
            [LocalFile] [Option("other")] public string? Other { get; init; }
        }

        public sealed record RouteResponse(string Where);

        private sealed class LocalHandler<TRequest> : IOperationHandler<TRequest, RouteResponse> where TRequest : IOperationRequest<RouteResponse>
        {
            public Task<RouteResponse> HandleAsync(TRequest request, OperationContext context) => Task.FromResult(new RouteResponse("local"));
        }

        private sealed class FakeEditor(bool alive) : IEditorGateway
        {
            public int AliveChecks;
            public List<string> Invoked { get; } = new();
            public List<object> Requests { get; } = new();

            public bool IsAlive()
            {
                AliveChecks++;
                return alive;
            }

            public Task<OperationOutcome> InvokeAsync(OperationDescriptor descriptor, object request)
            {
                Invoked.Add(descriptor.Name);
                Requests.Add(request);
                return Task.FromResult(alive
                    ? OperationOutcome.Success(descriptor, new RouteResponse("editor"), Array.Empty<OperationDiagnostic>())
                    : OperationOutcome.Failure(descriptor, new OperationError(OperationErrorKind.NotConnected, "no editor",
                        ExitCode: OperationExitCode.EditorNotConnected)));
            }
        }

        private static (OperationRouter Router, FakeEditor Editor, int[] Prepared) Build(bool editorAlive, IOperationPolicy? policy = null)
        {
            var services = new ServiceCollection();
            services.AddOperationHandler<WriteRequest, RouteResponse, LocalHandler<WriteRequest>>();
            services.AddOperationHandler<BulkRequest, RouteResponse, LocalHandler<BulkRequest>>();
            services.AddOperationHandler<DerivedRequest, RouteResponse, LocalHandler<DerivedRequest>>();
            services.AddOperationHandler<ReadRequest, RouteResponse, LocalHandler<ReadRequest>>();
            var invoker = new OperationInvoker(services.BuildServiceProvider(), policy: policy);
            var editor = new FakeEditor(editorAlive);
            int[] prepared = { 0 };
            var router = new OperationRouter(invoker, editor, () =>
            {
                prepared[0]++;
                return Task.CompletedTask;
            });
            return (router, editor, prepared);
        }

        private static OperationDescriptor Descriptor<T>() => OperationDescriptor.FromRequestType(typeof(T))!;

        private static string Where(OperationOutcome outcome) => ((RouteResponse)outcome.Result!).Where;

        [Fact]
        public void Descriptor_DerivesWriteOwnershipAndAffinity()
        {
            OperationDescriptor write = Descriptor<WriteRequest>();
            Assert.True(write.WritesAssets);
            Assert.True(write.EditorOwnsWrites);
            Assert.Equal(ThreadAffinity.Main, write.Affinity); // エディタの中では UI スレッド(AssetManager・Undo・ブラシと直列)

            OperationDescriptor bulk = Descriptor<BulkRequest>();
            Assert.True(bulk.WritesAssets);
            Assert.True(bulk.RunsInCallerProcess);
            Assert.False(bulk.EditorOwnsWrites);
            Assert.Equal(ThreadAffinity.Any, bulk.Affinity);

            OperationDescriptor derived = Descriptor<DerivedRequest>();
            Assert.False(derived.WritesAssets);
            Assert.False(derived.EditorOwnsWrites);

            OperationDescriptor read = Descriptor<ReadRequest>();
            Assert.False(read.WritesAssets);
            Assert.False(read.EditorOwnsWrites);

            Assert.False(Descriptor<SessionRequest>().EditorOwnsWrites); // Target=Editor は委譲ではなく常にエディタ
        }

        [Fact]
        public async Task AssetWrite_GoesToTheEditor_WhenItIsAlive()
        {
            (OperationRouter router, FakeEditor editor, int[] prepared) = Build(editorAlive: true);
            OperationOutcome outcome = await router.DispatchAsync(Descriptor<WriteRequest>(), new WriteRequest());
            Assert.True(outcome.Ok);
            Assert.Equal("editor", Where(outcome));
            Assert.Equal(OperationHosts.Editor, outcome.Host);
            Assert.Equal(new[] { "route.write" }, editor.Invoked);
            Assert.Equal(0, prepared[0]); // 委譲するときはこのプロセスの準備(索引走査)をしない
        }

        [Fact]
        public async Task AssetWrite_RunsInThisProcess_WhenNoEditor()
        {
            (OperationRouter router, FakeEditor editor, int[] prepared) = Build(editorAlive: false);
            OperationOutcome outcome = await router.DispatchAsync(Descriptor<WriteRequest>(), new WriteRequest());
            Assert.True(outcome.Ok);
            Assert.Equal("local", Where(outcome));
            Assert.Equal(OperationHosts.Headless, outcome.Host);
            Assert.Empty(editor.Invoked);
            Assert.Equal(1, prepared[0]);
            Assert.Empty(outcome.Diagnostics);
        }

        [Fact]
        public async Task CallerProcessWrite_StaysLocal_AndWarnsWhenAnEditorIsAlive()
        {
            (OperationRouter router, FakeEditor editor, _) = Build(editorAlive: true);
            OperationOutcome outcome = await router.DispatchAsync(Descriptor<BulkRequest>(), new BulkRequest());
            Assert.Equal("local", Where(outcome));
            Assert.Equal(OperationHosts.Headless, outcome.Host);
            Assert.Empty(editor.Invoked);
            OperationDiagnostic warning = Assert.Single(outcome.Diagnostics);
            Assert.Equal(DiagnosticLevel.Warning, warning.Level);
            Assert.Equal(OperationRouter.EditorDoesNotReloadWarning, warning.Message);

            (OperationRouter alone, _, _) = Build(editorAlive: false);
            Assert.Empty((await alone.DispatchAsync(Descriptor<BulkRequest>(), new BulkRequest())).Diagnostics);
        }

        [Fact]
        public async Task ReadsAndDerivedWrites_StayLocal_WithoutLookingForAnEditor()
        {
            (OperationRouter router, FakeEditor editor, _) = Build(editorAlive: true);
            Assert.Equal("local", Where(await router.DispatchAsync(Descriptor<ReadRequest>(), new ReadRequest())));
            OperationOutcome derived = await router.DispatchAsync(Descriptor<DerivedRequest>(), new DerivedRequest());
            Assert.Equal("local", Where(derived));
            Assert.Empty(derived.Diagnostics);
            Assert.Equal(0, editor.AliveChecks);
            Assert.Empty(editor.Invoked);
        }

        [Fact]
        public async Task SessionOperation_AlwaysGoesToTheEditor()
        {
            (OperationRouter router, FakeEditor editor, _) = Build(editorAlive: false);
            OperationOutcome outcome = await router.DispatchAsync(Descriptor<SessionRequest>(), new SessionRequest());
            Assert.False(outcome.Ok);
            Assert.Equal(OperationErrorKind.NotConnected, outcome.Error!.Kind);
            Assert.Equal(new[] { "route.session" }, editor.Invoked);
        }

        // 委譲する op はこのプロセスの OperationInvoker を通らない。振り分けが手前で見ないと、呼び出し側の制限が委譲で外れる。
        [Fact]
        public async Task CallerPolicy_IsCheckedBeforeDelegation()
        {
            (OperationRouter readOnly, FakeEditor editor, _) = Build(editorAlive: true, new OperationPolicy { ReadOnly = true });
            OperationOutcome write = await readOnly.DispatchAsync(Descriptor<WriteRequest>(), new WriteRequest());
            Assert.Equal(OperationErrorKind.PolicyDenied, write.Error!.Kind);
            OperationOutcome session = await readOnly.DispatchAsync(Descriptor<SessionRequest>(), new SessionRequest());
            Assert.Equal(OperationErrorKind.PolicyDenied, session.Error!.Kind);
            Assert.Empty(editor.Invoked);
            Assert.True((await readOnly.DispatchAsync(Descriptor<ReadRequest>(), new ReadRequest())).Ok);

            (OperationRouter denied, FakeEditor editor2, _) = Build(editorAlive: true, new OperationPolicy().Deny("route.write"));
            Assert.Equal(OperationErrorKind.PolicyDenied, (await denied.DispatchAsync(Descriptor<WriteRequest>(), new WriteRequest())).Error!.Kind);
            Assert.Empty(editor2.Invoked);
        }

        // エディタの作業ディレクトリは exe の場所。相対パスのまま送ると見つからないか、別のファイルを読む。
        [Fact]
        public async Task LocalFileArguments_AreMadeAbsoluteBeforeDelegation()
        {
            (OperationRouter router, FakeEditor editor, _) = Build(editorAlive: true);
            string absolute = System.IO.Path.GetFullPath("already-absolute.json");
            var original = new FileRequest { AssetPath = "/Game/Rel/Asset", File = "graph.json", Other = absolute };

            await router.DispatchAsync(Descriptor<FileRequest>(), original);

            var sent = Assert.IsType<FileRequest>(Assert.Single(editor.Requests));
            Assert.Equal(System.IO.Path.GetFullPath("graph.json"), sent.File);
            Assert.True(System.IO.Path.IsPathFullyQualified(sent.File!));
            Assert.Equal(absolute, sent.Other);
            Assert.Equal("/Game/Rel/Asset", sent.AssetPath); // 仮想パスは触らない
            Assert.Equal("graph.json", original.File);        // 元の request は変えない

            // 本体の契約: エディタへ行くファイル引数に印が付いている。
            foreach ((Type type, string property) in new[]
            {
                (typeof(ZenEditor.Operations.Contracts.MaterialCreateRequest), "GraphFile"),
                (typeof(ZenEditor.Operations.Contracts.TerrainImportHeightmapRequest), "File"),
                (typeof(ZenEditor.Operations.Contracts.TerrainImportHeightmapRequest), "MaterialIds"),
                (typeof(ZenEditor.Operations.Contracts.TerrainPaintRequest), "Image"),
                (typeof(ZenEditor.Operations.Contracts.EffectApplyRequest), "TomlFile"),
                (typeof(ZenEditor.Operations.Contracts.EffectEditRequest), "TomlFile"),
            })
            {
                Assert.True(Attribute.IsDefined(type.GetProperty(property)!, typeof(LocalFileAttribute)), $"{type.Name}.{property}");
            }
        }

        // 契約が手元に無い op(エディタだけが公開するプラグインの op)は MCP が生の JSON-RPC で送る = 振り分けを通らない。
        // 呼び出し側の方針を名前・readOnly・capability で判定できること。
        [Fact]
        public void RemoteOperations_AreJudgedByTheCallerPolicy()
        {
            (OperationRouter readOnly, _, _) = Build(editorAlive: true, new OperationPolicy { ReadOnly = true });
            Assert.Equal(OperationErrorKind.PolicyDenied, readOnly.CheckRemote("plugin.write", readOnly: false, Array.Empty<string>())!.Kind);
            Assert.Null(readOnly.CheckRemote("plugin.read", readOnly: true, Array.Empty<string>()));

            (OperationRouter denied, _, _) = Build(editorAlive: true, new OperationPolicy().Deny("plugin").Deny("other.exact").Deny("capability:eval"));
            Assert.NotNull(denied.CheckRemote("plugin.anything", true, Array.Empty<string>()));   // group
            Assert.NotNull(denied.CheckRemote("other.exact", true, Array.Empty<string>()));       // 名前
            Assert.NotNull(denied.CheckRemote("third.run", true, new[] { "eval" }));              // capability
            Assert.Null(denied.CheckRemote("third.run", true, Array.Empty<string>()));

            (OperationRouter open, _, _) = Build(editorAlive: true);
            Assert.Null(open.CheckRemote("plugin.write", false, Array.Empty<string>()));
        }

        private sealed class OverlapProbe
        {
            public int Active;
            public int MaxActive;
        }

        private sealed class SlowHandler<TRequest>(OverlapProbe probe) : IOperationHandler<TRequest, RouteResponse> where TRequest : IOperationRequest<RouteResponse>
        {
            public async Task<RouteResponse> HandleAsync(TRequest request, OperationContext context)
            {
                int active = System.Threading.Interlocked.Increment(ref probe.Active);
                lock (probe)
                {
                    probe.MaxActive = Math.Max(probe.MaxActive, active);
                }
                await Task.Delay(30); // 「読む → 変える → 確定」の途中の await の代役
                System.Threading.Interlocked.Decrement(ref probe.Active);
                return new RouteResponse("local");
            }
        }

        // ハンドラは途中で await する(ロード待ち・保存)。アセットを書く op を並行に走らせると、同じアセットへの部分更新が後勝ちで消える
        // (保存済みのファイルを読んで丸ごと置き換える op が 2 つ)。ホストの中では 1 つずつ。読み取りは並行のまま。
        [Fact]
        public async Task AssetWrites_RunOneAtATime_WithinAHost()
        {
            var probe = new OverlapProbe();
            var services = new ServiceCollection();
            services.AddSingleton(probe);
            services.AddOperationHandler<WriteRequest, RouteResponse, SlowHandler<WriteRequest>>();
            services.AddOperationHandler<ReadRequest, RouteResponse, SlowHandler<ReadRequest>>();
            var invoker = new OperationInvoker(services.BuildServiceProvider());

            OperationOutcome[] writes = await Task.WhenAll(Enumerable.Range(0, 4)
                .Select(_ => Task.Run(() => invoker.InvokeAsync(Descriptor<WriteRequest>(), new WriteRequest()))));
            Assert.All(writes, o => Assert.True(o.Ok));
            Assert.Equal(1, probe.MaxActive);

            probe.MaxActive = 0;
            await Task.WhenAll(Enumerable.Range(0, 4)
                .Select(_ => Task.Run(() => invoker.InvokeAsync(Descriptor<ReadRequest>(), new ReadRequest()))));
            Assert.True(probe.MaxActive > 1, "read-only operations should not be serialized");
        }

        // MCP の表は署名が同じなら取り直した表を捨てる。方針の判定に使う属性(readOnly / capabilities)が署名に入っていないと、
        // 同じ名前のまま属性だけ変わった op を古い readOnly で判定してしまう。
        [Fact]
        public void McpTableSignature_ChangesWhenRemoteAttributesChange()
        {
            static Dictionary<string, (bool ReadOnly, string[] Capabilities)> Table(bool readOnly, params string[] capabilities) =>
                new() { ["plugin_run"] = (readOnly, capabilities) };

            string baseline = McpAdapter.SignatureOf(true, Table(true));
            Assert.Equal(baseline, McpAdapter.SignatureOf(true, Table(true)));
            Assert.NotEqual(baseline, McpAdapter.SignatureOf(true, Table(false)));
            Assert.NotEqual(baseline, McpAdapter.SignatureOf(true, Table(true, "eval")));
            Assert.NotEqual(baseline, McpAdapter.SignatureOf(false, Table(true)));
        }

        [Fact]
        public async Task Envelope_CarriesTheHost()
        {
            (OperationRouter router, _, _) = Build(editorAlive: true);
            OperationOutcome outcome = await router.DispatchAsync(Descriptor<WriteRequest>(), new WriteRequest());
            JsonNode envelope = JsonSerializer.SerializeToNode(CliOutput.Envelope(outcome), OperationSchema.Json)!;
            Assert.Equal("editor", envelope["host"]!.GetValue<string>());
        }

        //--- 契約(本体のカタログ)---

        // エディタへ委譲される op は、共有ハンドラ(zen.exe とエディタの両方が登録する)に実装がある。
        // 無いものを EditorOwnsWrites のままにすると、エディタ起動中だけ「ハンドラが無い」で落ちる。
        [Fact]
        public void EveryDelegatedOperation_HasASharedHandler()
        {
            var services = new ServiceCollection();
            services.AddHeadlessOperationHandlers();
            var registered = new HashSet<Type>(services.Select(s => s.ServiceType));
            OperationCatalog catalog = OperationCatalog.From(typeof(OperationAttribute).Assembly);

            List<string> missing = catalog.All.Where(d => d.EditorOwnsWrites && !registered.Contains(d.HandlerType)).Select(d => d.Name).ToList();
            Assert.True(missing.Count == 0, "delegated operations without a shared handler: " + string.Join(", ", missing));

            // 代表: 委譲されるもの / 呼び出しプロセスに残るもの / アセットを書かないもの。
            Assert.True(catalog.TryGet("terrain.paint", out OperationDescriptor paint) && paint.EditorOwnsWrites);
            Assert.True(catalog.TryGet("material.create", out OperationDescriptor material) && material.EditorOwnsWrites);
            Assert.True(catalog.TryGet("assets.set", out OperationDescriptor set) && set.EditorOwnsWrites);
            Assert.True(catalog.TryGet("resave-assets", out OperationDescriptor resave) && resave.RunsInCallerProcess && !resave.EditorOwnsWrites);
            Assert.True(catalog.TryGet("level.import-scene", out OperationDescriptor import) && !import.EditorOwnsWrites);
            Assert.True(catalog.TryGet("cook", out OperationDescriptor cook) && !cook.WritesAssets && !cook.EditorOwnsWrites);
            // 自分を子プロセスで起動する計測は、エディタのプロセスで走らせてはいけない。
            Assert.True(catalog.TryGet("bench.level-open", out OperationDescriptor bench) && !bench.EditorOwnsWrites);
            Assert.True(catalog.TryGet("editor.start", out OperationDescriptor start) && !start.EditorOwnsWrites);
        }
    }
}
