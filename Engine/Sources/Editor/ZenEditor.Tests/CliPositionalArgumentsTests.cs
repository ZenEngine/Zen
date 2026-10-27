using System;
using System.Collections.Generic;
using System.CommandLine;
using System.Linq;
using System.Threading.Tasks;
using Xunit;
using ZenEditor.CLI;
using ZenEditor.Operations;
using ZenEditor.Operations.Contracts;

namespace ZenEditor.Tests
{
    /// <summary>
    /// 省略可能な位置引数の後に必須の位置引数が続く形(Docs/Design/Operations.md §2: `world find-entity [asset] &lt;query&gt;`)。
    /// System.CommandLine は左から詰めるので、CLI が必須のものから埋め直す。
    /// </summary>
    public class CliPositionalArgumentsTests
    {
        private static OperationParameter Positional(string name, bool required) =>
            new(name, name, IsOption: false, ParameterKind.String, Nullable: !required, required, null);

        private static OperationParameter Option(string name) =>
            new(name, name, IsOption: true, ParameterKind.String, Nullable: true, Required: false, null);

        [Fact]
        public void Refill_FillsRequiredFirst_ThenOptionalFromTheLeft()
        {
            OperationParameter[] optReq = [Positional("asset", false), Positional("query", true)];
            Assert.Equal(new object?[] { null, "Sun" }, Refilled(optReq, [null, "Sun"]));        // 詰め直しが無ければ asset=Sun
            Assert.Equal(new object?[] { null, "Sun" }, Refilled(optReq, ["Sun", null]));        // System.CommandLine が左へ詰めた形
            Assert.Equal(new object?[] { "/Game/L", "Sun" }, Refilled(optReq, ["/Game/L", "Sun"]));
            Assert.Equal(new object?[] { null, null }, Refilled(optReq, [null, null]));

            // [a] <b> [c]: 2 個なら a と b(c は余りが無い)。3 個なら全部。オプションの位置は触らない。
            OperationParameter[] mixed = [Positional("a", false), Option("flag"), Positional("b", true), Positional("c", false)];
            Assert.Equal(new object?[] { "x", "F", "y", null }, Refilled(mixed, ["x", "F", "y", null]));
            Assert.Equal(new object?[] { null, "F", "x", null }, Refilled(mixed, ["x", "F", null, null]));
            Assert.Equal(new object?[] { "x", null, "y", "z" }, Refilled(mixed, ["x", null, "y", "z"]));

            static object?[] Refilled(OperationParameter[] parameters, object?[] raw)
            {
                CliAdapter.RefillPositionals(parameters, raw);
                return raw;
            }
        }

        [Fact]
        public void OnlyTheLeadingOptionalForm_IsRefilled_AndOnlyWithStrings()
        {
            Assert.True(CliAdapter.HasLeadingOptionalPositional(new FakeBinding("x", [Positional("asset", false), Positional("query", true)])));
            Assert.False(CliAdapter.HasLeadingOptionalPositional(new FakeBinding("x", [Positional("asset", true), Positional("field", false)]))); // assets get <asset> [field]
            Assert.False(CliAdapter.HasLeadingOptionalPositional(new FakeBinding("x", [Positional("a", false), Option("o")])));
            Assert.Throws<InvalidOperationException>(() => CliAdapter.HasLeadingOptionalPositional(new FakeBinding("x",
                [Positional("asset", false), new OperationParameter("n", "n", false, ParameterKind.Int32, false, true, null)])));
        }

        [Fact]
        public async Task WorldFindEntity_OneTokenIsTheQuery_TwoAreAssetAndQuery()
        {
            object? captured = null;
            var root = new RootCommand("test");
            CliAdapter.Populate(root, OperationCatalog.From(typeof(OperationAttribute).Assembly),
                CliAdapter.CollectBindings([typeof(OperationAttribute).Assembly]),
                (descriptor, request) =>
                {
                    captured = request;
                    return Task.FromResult(OperationOutcome.Success(descriptor, null, Array.Empty<OperationDiagnostic>()));
                },
                new CliOutput(json: true, rawStdout: null));

            Assert.Equal(0, await root.Parse(["world", "find-entity", "Sun"]).InvokeAsync());
            WorldFindEntityRequest one = Assert.IsType<WorldFindEntityRequest>(captured);
            Assert.Null(one.Asset);
            Assert.Equal("Sun", one.Query);

            Assert.Equal(0, await root.Parse(["world", "find-entity", "/Game/L", "Sun", "--type", "LightComponent"]).InvokeAsync());
            WorldFindEntityRequest two = Assert.IsType<WorldFindEntityRequest>(captured);
            Assert.Equal(("/Game/L", "Sun", "LightComponent"), (two.Asset, two.Query, two.Type));

            captured = null;
            Assert.Equal(OperationExitCode.InvalidArguments, await root.Parse(["world", "find-entity"]).InvokeAsync()); // query が無い
            Assert.Null(captured);

            // 1 個だけ省略可能な位置引数の op は従来どおり(詰め直し無し)。
            Assert.Equal(0, await root.Parse(["world", "list-entities", "/Game/L", "--depth", "1"]).InvokeAsync());
            WorldListEntitiesRequest list = Assert.IsType<WorldListEntitiesRequest>(captured);
            Assert.Equal(("/Game/L", 1), (list.Asset, list.Depth));
            Assert.Equal(0, await root.Parse(["world", "list-entities"]).InvokeAsync());
            Assert.Null(Assert.IsType<WorldListEntitiesRequest>(captured).Asset);

            // entity describe [asset] <object> も同じ規則(1 個 = object、2 個 = asset と object)。
            Assert.Equal(0, await root.Parse(["entity", "describe", "Root/Lamp"]).InvokeAsync());
            EntityDescribeRequest describe = Assert.IsType<EntityDescribeRequest>(captured);
            Assert.Equal((null, "Root/Lamp"), (describe.Asset, describe.Object));
            Assert.Equal(0, await root.Parse(["entity", "describe", "/Game/L", "e2"]).InvokeAsync());
            describe = Assert.IsType<EntityDescribeRequest>(captured);
            Assert.Equal(("/Game/L", "e2"), (describe.Asset, describe.Object));

            // assets set <path> [object] <json>: 省略可能な位置が真ん中でも同じ規則(2 個 = path と json、3 個 = 全部)。
            Assert.Equal(0, await root.Parse(["assets", "set", "/Game/D", "{\"Ammo\":1}"]).InvokeAsync());
            AssetsSetRequest set = Assert.IsType<AssetsSetRequest>(captured);
            Assert.Equal(("/Game/D", null, "{\"Ammo\":1}"), (set.Path, set.Object, set.Values));
            Assert.Equal(0, await root.Parse(["assets", "set", "/Game/L", "e2/c2", "{\"_radius\":1}", "--no-save"]).InvokeAsync());
            set = Assert.IsType<AssetsSetRequest>(captured);
            Assert.Equal(("/Game/L", "e2/c2", "{\"_radius\":1}", true), (set.Path, set.Object, set.Values, set.NoSave));
            Assert.Equal(OperationExitCode.InvalidArguments, await root.Parse(["assets", "set", "/Game/D"]).InvokeAsync()); // json が無い

            // 構造編集(段 3-b): entity add-component [asset] <object> <type>(2 個 = object と type、3 個 = 全部)、world create-entity [asset](0 / 1 個)。
            Assert.Equal(0, await root.Parse(["entity", "add-component", "Root/Lamp", "TagComponent"]).InvokeAsync());
            EntityAddComponentRequest add = Assert.IsType<EntityAddComponentRequest>(captured);
            Assert.Equal((null, "Root/Lamp", "TagComponent"), (add.Asset, add.Object, add.Type));
            Assert.Equal(0, await root.Parse(["entity", "add-component", "/Game/P", "e2", "TagComponent", "--no-save"]).InvokeAsync());
            add = Assert.IsType<EntityAddComponentRequest>(captured);
            Assert.Equal(("/Game/P", "e2", "TagComponent", true), (add.Asset, add.Object, add.Type, add.NoSave));
            Assert.Equal(0, await root.Parse(["entity", "remove-component", "e2/c2"]).InvokeAsync());
            Assert.Equal((null, "e2/c2"), (Assert.IsType<EntityRemoveComponentRequest>(captured).Asset, Assert.IsType<EntityRemoveComponentRequest>(captured).Object));
            Assert.Equal(0, await root.Parse(["world", "create-entity", "--name", "X", "--parent", "Root"]).InvokeAsync());
            WorldCreateEntityRequest create = Assert.IsType<WorldCreateEntityRequest>(captured);
            Assert.Equal((null, "X", "Root"), (create.Asset, create.Name, create.Parent));
            Assert.Equal(0, await root.Parse(["world", "create-entity", "/Game/L", "--components", "A", "B"]).InvokeAsync());
            create = Assert.IsType<WorldCreateEntityRequest>(captured);
            Assert.Equal("/Game/L", create.Asset);
            Assert.Equal(new[] { "A", "B" }, create.Components);
            Assert.Equal(OperationExitCode.InvalidArguments, await root.Parse(["entity", "destroy"]).InvokeAsync()); // object が無い
        }

        private sealed class FakeBinding(string name, IReadOnlyList<OperationParameter> parameters) : IOperationBinding
        {
            public string OperationName => name;
            public Type RequestType => typeof(object);
            public IReadOnlyList<OperationParameter> Parameters => parameters;
            public object Bind(IReadOnlyDictionary<string, object?> values) => values.ToDictionary(kv => kv.Key, kv => kv.Value);
        }
    }
}
