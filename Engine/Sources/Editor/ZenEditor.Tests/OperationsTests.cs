using System;
using System.Collections.Generic;
using System.CommandLine;
using System.IO;
using System.Linq;
using System.Text;
using System.Text.Json;
using System.Text.Json.Nodes;
using System.Threading;
using System.Threading.Tasks;
using Microsoft.Extensions.DependencyInjection;
using Xunit;
using ZenEditor.CLI;
using ZenEditor.Operations;
using ZenEditor.Operations.Contracts;
using ZenEditor.Operations.Hosting;

[assembly: OperationGroup("test", "test operations")]

namespace ZenEditor.Tests
{
    /// <summary>
    /// Operations 基盤(Docs/Design/Operations.md)の 3 層テストのうち「直接 handler」と「CLI 投影」。
    /// 単一定義(契約 record + [Operation])から descriptor / binding / schema / CLI / envelope が導出されることを固定する。
    /// </summary>
    public class OperationsTests
    {
        //--- 契約 → descriptor / binding / schema ---

        [Fact]
        public void Catalog_CollectsHeadlessContracts_WithMetadata()
        {
            OperationCatalog catalog = OperationCatalog.From(typeof(OperationAttribute).Assembly);

            Assert.True(catalog.TryGet("cook", out OperationDescriptor cook));
            Assert.Equal(OperationTarget.Headless, cook.Target);
            Assert.Equal(typeof(CookRequest), cook.RequestType);
            Assert.Equal(typeof(CookResponse), cook.ResponseType);
            Assert.Equal(typeof(IOperationHandler<CookRequest, CookResponse>), cook.HandlerType);
            Assert.Equal(TimeSpan.FromSeconds(600), cook.Timeout);
            Assert.Equal(string.Empty, cook.Group);
            Assert.Equal("cook", cook.Leaf);

            Assert.True(catalog.TryGet("resave-assets", out OperationDescriptor resave));
            Assert.Equal(Timeout.InfiniteTimeSpan, resave.Timeout); // TimeoutSeconds = 0 → 無制限
        }

        [Fact]
        public void GeneratedBinding_BuildsRequest_KeepingRecordDefaults()
        {
            IReadOnlyDictionary<string, IOperationBinding> bindings =
                CliAdapter.CollectBindings(new[] { typeof(OperationAttribute).Assembly });

            IOperationBinding cook = bindings["cook"];
            Assert.Equal(typeof(CookRequest), cook.RequestType);
            Assert.Collection(cook.Parameters,
                p => { Assert.Equal("AssetPath", p.PropertyName); Assert.False(p.IsOption); Assert.Equal(ParameterKind.String, p.Kind); },
                p => { Assert.Equal("Out", p.PropertyName); Assert.True(p.IsOption); Assert.Equal("--out", p.CliName); Assert.True(p.Nullable); },
                p => { Assert.Equal("Runtime", p.PropertyName); Assert.True(p.IsOption); Assert.Equal("--runtime", p.CliName); Assert.Equal(ParameterKind.Boolean, p.Kind); Assert.False(p.Required); },
                p => { Assert.Equal("Closure", p.PropertyName); Assert.True(p.IsOption); Assert.Equal("--closure", p.CliName); Assert.Equal(ParameterKind.Boolean, p.Kind); Assert.False(p.Required); });

            var full = (CookRequest)cook.Bind(new Dictionary<string, object?> { ["AssetPath"] = "/Game/A", ["Out"] = "X" });
            Assert.Equal("/Game/A", full.AssetPath);
            Assert.Equal("X", full.Out);

            // 未指定は record の既定値のまま(上書きしない)。
            var partial = (CookRequest)cook.Bind(new Dictionary<string, object?> { ["AssetPath"] = "/Game/B" });
            Assert.Null(partial.Out);
            Assert.False(partial.Runtime);
            Assert.False(partial.Closure);

            IOperationBinding reimport = bindings["reimport-scene"];
            Assert.True(reimport.Parameters.Single(p => p.PropertyName == "Into").Required);
        }

        [Fact]
        public void Schema_IsDerivedFromContract_CamelCase()
        {
            OperationCatalog catalog = OperationCatalog.From(typeof(OperationAttribute).Assembly);
            catalog.TryGet("cook", out OperationDescriptor cook);

            JsonNode input = OperationSchema.InputSchema(cook);
            JsonNode output = OperationSchema.OutputSchema(cook);
            Assert.NotNull(input["properties"]!["assetPath"]);
            Assert.NotNull(input["properties"]!["out"]);
            Assert.NotNull(output["properties"]!["outputFile"]);
        }

        //--- invoker(直接 handler) ---

        [Operation("test.echo", Description = "echo", Target = OperationTarget.Editor, ReadOnly = true, TimeoutSeconds = 0.2)]
        public sealed record EchoRequest : IOperationRequest<EchoResponse>
        {
            [Argument(Optional = true)] public string Text { get; init; } = "default";
            [Option("delay-ms")] public int DelayMs { get; init; }
            [Option("fail")] public bool Fail { get; init; }
            [Option("wait")] public bool Wait { get; init; } = true; // 未指定なら true のまま(bool 既定値の保持)
        }

        public sealed record EchoResponse(string Text) : IHasSummary
        {
            public string Summary => "echo: " + Text;
        }

        internal sealed class EchoHandler : IOperationHandler<EchoRequest, EchoResponse>
        {
            public async Task<EchoResponse> HandleAsync(EchoRequest request, OperationContext context)
            {
                context.Info("handling " + request.Text);
                if (request.Fail)
                {
                    throw new OperationException("boom", OperationExitCode.InvalidArguments);
                }
                if (request.DelayMs > 0)
                {
                    await Task.Delay(request.DelayMs, context.Cancellation);
                }
                return new EchoResponse(request.Text);
            }
        }

        [Operation("test.gated", Description = "gated", Capabilities = new[] { "eval" })]
        public sealed record GatedRequest : IOperationRequest<EchoResponse>;

        [Operation("test.hinted", Description = "fails with a hint", ReadOnly = false)]
        public sealed record HintedRequest : IOperationRequest<EchoResponse>;

        internal sealed class HintedHandler : IOperationHandler<HintedRequest, EchoResponse>
        {
            public Task<EchoResponse> HandleAsync(HintedRequest request, OperationContext context)
                => throw new OperationException("nope") { Hint = "try test.echo instead" };
        }

        private static (OperationInvoker Invoker, OperationCatalog Catalog) Host(params string[] capabilities)
        {
            var services = new ServiceCollection();
            services.AddOperationHandler<EchoRequest, EchoResponse, EchoHandler>();
            services.AddOperationHandler<HintedRequest, EchoResponse, HintedHandler>();
            ServiceProvider provider = services.BuildServiceProvider();
            OperationCatalog catalog = OperationCatalog.From(typeof(OperationsTests).Assembly);
            return (new OperationInvoker(provider, new HashSet<string>(capabilities)), catalog);
        }

        //--- AgentOperations.md: hint / policy / group ---

        [Fact]
        public async Task Invoker_OperationException_CarriesHint_IntoEnvelopeAndJsonRpc()
        {
            (OperationInvoker invoker, OperationCatalog catalog) = Host();
            catalog.TryGet("test.hinted", out OperationDescriptor hinted);
            OperationOutcome outcome = await invoker.InvokeAsync(hinted, new HintedRequest());
            Assert.False(outcome.Ok);
            Assert.Equal("try test.echo instead", outcome.Error!.Hint);

            JsonNode envelope = JsonSerializer.SerializeToNode(CliOutput.Envelope(outcome), OperationSchema.Json)!;
            Assert.Equal("try test.echo instead", envelope["error"]!["hint"]!.GetValue<string>());

            JsonObject rpc = ZenEditor.Operations.JsonRpc.JsonRpcCodec.FromOutcome(1, outcome);
            OperationOutcome back = ZenEditor.Operations.JsonRpc.JsonRpcCodec.ToOutcome(hinted, rpc);
            Assert.Equal("try test.echo instead", back.Error!.Hint);
        }

        [Fact]
        public async Task Invoker_Policy_DeniesBeforeHandler_SameForEveryEntrance()
        {
            var services = new ServiceCollection();
            services.AddOperationHandler<EchoRequest, EchoResponse, EchoHandler>();
            ServiceProvider provider = services.BuildServiceProvider();
            OperationCatalog catalog = OperationCatalog.From(typeof(OperationsTests).Assembly);
            catalog.TryGet("test.echo", out OperationDescriptor echo);
            catalog.TryGet("test.hinted", out OperationDescriptor hinted);

            var byName = new OperationInvoker(provider, policy: new OperationPolicy().Deny("test.echo"));
            OperationOutcome denied = await byName.InvokeAsync(echo, new EchoRequest());
            Assert.Equal(OperationErrorKind.PolicyDenied, denied.Error!.Kind);
            Assert.Equal(OperationExitCode.PolicyDenied, denied.ExitCode);
            Assert.NotNull(denied.Error.Hint);
            Assert.Equal(ZenEditor.Operations.JsonRpc.JsonRpcError.PolicyDenied,
                ZenEditor.Operations.JsonRpc.JsonRpcError.FromKind(OperationErrorKind.PolicyDenied));

            var byGroup = new OperationInvoker(provider, policy: new OperationPolicy().Deny("test"));
            Assert.Equal(OperationErrorKind.PolicyDenied, (await byGroup.InvokeAsync(echo, new EchoRequest())).Error!.Kind);

            var readOnly = new OperationInvoker(provider, policy: new OperationPolicy { ReadOnly = true });
            Assert.True((await readOnly.InvokeAsync(echo, new EchoRequest())).Ok); // ReadOnly=true の op は通る
            Assert.Equal(OperationErrorKind.PolicyDenied, (await readOnly.InvokeAsync(hinted, new HintedRequest())).Error!.Kind);
        }

        [Fact]
        public void Catalog_GroupDescription_ComesFromAssemblyAttribute()
        {
            OperationCatalog.CollectGroups(typeof(OperationsTests).Assembly);
            Assert.Equal("test operations", OperationCatalog.DescribeGroup("test"));
            Assert.Equal(string.Empty, OperationCatalog.DescribeGroup("no-such-group"));
            OperationCatalog.CollectGroups(typeof(OperationAttribute).Assembly);
            Assert.NotEqual(string.Empty, OperationCatalog.DescribeGroup("game"));
            JsonObject described = ZenEditor.Operations.JsonRpc.JsonRpcCodec.DescribeOperation(
                OperationDescriptor.FromRequestType(typeof(EchoRequest))!);
            Assert.Equal("test", described["group"]!.GetValue<string>());
            Assert.Equal("test operations", described["groupDescription"]!.GetValue<string>());
        }

        [Fact]
        public async Task Invoker_Success_CarriesResultAndDiagnostics()
        {
            (OperationInvoker invoker, OperationCatalog catalog) = Host();
            catalog.TryGet("test.echo", out OperationDescriptor d);

            OperationOutcome outcome = await invoker.InvokeAsync(d, new EchoRequest { Text = "hi" });

            Assert.True(outcome.Ok);
            Assert.Equal(0, outcome.ExitCode);
            Assert.Equal("hi", Assert.IsType<EchoResponse>(outcome.Result).Text);
            Assert.Single(outcome.Diagnostics, x => x.Level == DiagnosticLevel.Info && x.Message == "handling hi");
        }

        [Fact]
        public async Task Invoker_OperationException_MapsExitCode()
        {
            (OperationInvoker invoker, OperationCatalog catalog) = Host();
            catalog.TryGet("test.echo", out OperationDescriptor d);

            OperationOutcome outcome = await invoker.InvokeAsync(d, new EchoRequest { Fail = true });

            Assert.False(outcome.Ok);
            Assert.Equal(OperationExitCode.InvalidArguments, outcome.ExitCode);
            Assert.Equal(OperationErrorKind.InvalidArguments, outcome.Error!.Kind);
            Assert.Equal("boom", outcome.Error.Message);
            Assert.NotEmpty(outcome.Diagnostics); // 失敗しても積んだ診断は残る
        }

        [Fact]
        public async Task Invoker_Timeout_IsExitCode5()
        {
            (OperationInvoker invoker, OperationCatalog catalog) = Host();
            catalog.TryGet("test.echo", out OperationDescriptor d); // TimeoutSeconds = 0.2

            OperationOutcome outcome = await invoker.InvokeAsync(d, new EchoRequest { DelayMs = 5000 });

            Assert.Equal(OperationErrorKind.Timeout, outcome.Error!.Kind);
            Assert.Equal(OperationExitCode.Timeout, outcome.ExitCode);
        }

        [Fact]
        public async Task Invoker_MissingCapability_And_MissingHandler()
        {
            (OperationInvoker invoker, OperationCatalog catalog) = Host();
            catalog.TryGet("test.gated", out OperationDescriptor gated);

            OperationOutcome noCap = await invoker.InvokeAsync(gated, new GatedRequest());
            Assert.Equal(OperationErrorKind.CapabilityMissing, noCap.Error!.Kind);

            (OperationInvoker withCap, _) = Host("eval");
            OperationOutcome noHandler = await withCap.InvokeAsync(gated, new GatedRequest());
            Assert.Equal(OperationErrorKind.NoHandler, noHandler.Error!.Kind);
        }

        //--- CLI 投影(argv → binding → dispatcher → envelope / 終了コード) ---

        private static (RootCommand Root, MemoryStream Stdout, List<(OperationDescriptor, object)> Calls) Cli(bool json)
        {
            var calls = new List<(OperationDescriptor, object)>();
            var stdout = new MemoryStream();
            var output = new CliOutput(json, stdout);
            OperationCatalog catalog = OperationCatalog.From(typeof(OperationsTests).Assembly);
            IReadOnlyDictionary<string, IOperationBinding> bindings = CliAdapter.CollectBindings(new[] { typeof(OperationsTests).Assembly });
            (OperationInvoker invoker, _) = Host("eval");
            var root = new RootCommand("test");
            CliAdapter.Populate(root, catalog, bindings, (d, r) =>
            {
                calls.Add((d, r));
                return invoker.InvokeAsync(d, r);
            }, output);
            return (root, stdout, calls);
        }

        [Fact]
        public async Task Cli_GroupBecomesSubcommand_AndBindsArgv()
        {
            (RootCommand root, _, List<(OperationDescriptor, object)> calls) = Cli(json: false);

            int exit = await root.Parse(new[] { "test", "echo", "hello", "--delay-ms", "5" }).InvokeAsync();

            Assert.Equal(0, exit);
            (OperationDescriptor d, object r) = Assert.Single(calls);
            Assert.Equal("test.echo", d.Name);
            var request = Assert.IsType<EchoRequest>(r);
            Assert.Equal("hello", request.Text);
            Assert.Equal(5, request.DelayMs);
            Assert.True(request.Wait); // 未指定の bool は record 既定値(true)を保つ
            Assert.False(request.Fail);
        }

        [Fact]
        public async Task Cli_Json_WritesExactlyOneEnvelope_ToRawStdout()
        {
            (RootCommand root, MemoryStream stdout, _) = Cli(json: true);

            int exit = await root.Parse(new[] { "test", "echo", "x" }).InvokeAsync();

            Assert.Equal(0, exit);
            string text = Encoding.UTF8.GetString(stdout.ToArray());
            Assert.Single(text.TrimEnd('\n').Split('\n')); // 1 行 = 1 envelope
            JsonNode env = JsonNode.Parse(text)!;
            Assert.True((bool)env["ok"]!);
            Assert.Equal("test.echo", (string)env["operation"]!);
            Assert.Equal("x", (string)env["result"]!["text"]!);
            Assert.Null(env["result"]!["summary"]); // Summary は人間向け表示専用(JSON に出さない)
            Assert.Equal("info", (string)env["diagnostics"]![0]!["level"]!);
        }

        [Fact]
        public async Task Cli_Json_Failure_HasErrorAndExitCode()
        {
            (RootCommand root, MemoryStream stdout, _) = Cli(json: true);

            int exit = await root.Parse(new[] { "test", "echo", "x", "--fail" }).InvokeAsync();

            Assert.Equal(OperationExitCode.InvalidArguments, exit);
            JsonNode env = JsonNode.Parse(Encoding.UTF8.GetString(stdout.ToArray()))!;
            Assert.False((bool)env["ok"]!);
            Assert.Equal(2, (int)env["error"]!["code"]!);
            Assert.Equal("invalidArguments", (string)env["error"]!["kind"]!);
            Assert.Null(env["result"]);
        }

        [Fact]
        public async Task Cli_RequiredOption_Missing_IsExitCode2_WithoutDispatch()
        {
            var calls = new List<(OperationDescriptor, object)>();
            var stdout = new MemoryStream();
            OperationCatalog catalog = OperationCatalog.From(typeof(OperationAttribute).Assembly);
            IReadOnlyDictionary<string, IOperationBinding> bindings = CliAdapter.CollectBindings(new[] { typeof(OperationAttribute).Assembly });
            var root = new RootCommand("test");
            CliAdapter.Populate(root, catalog, bindings, (d, r) =>
            {
                calls.Add((d, r));
                return Task.FromResult(OperationOutcome.Success(d, null, Array.Empty<OperationDiagnostic>()));
            }, new CliOutput(true, stdout));

            int exit = await root.Parse(new[] { "reimport-scene", "C:/x.fbx" }).InvokeAsync(); // --into 無し

            Assert.Equal(OperationExitCode.InvalidArguments, exit);
            Assert.Empty(calls);
            JsonNode env = JsonNode.Parse(Encoding.UTF8.GetString(stdout.ToArray()))!;
            Assert.Contains("--into", (string)env["error"]!["message"]!);
        }
    }
}
