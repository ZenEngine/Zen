using System;
using System.Collections.Generic;
using System.CommandLine;
using System.IO;
using System.Linq;
using System.Text;
using System.Text.Json;
using System.Text.Json.Nodes;
using System.Threading.Tasks;
using Xunit;
using ZenEditor.CLI;
using ZenEditor.Operations;
using ZenEditor.Operations.Contracts;

namespace ZenEditor.Tests
{
    /// <summary>
    /// 構造のある引数(座標・矩形・点列。Docs/Design/Operations.md §2): 契約は数値の配列で、JSON(MCP / JSON-RPC)は配列のまま、
    /// コマンドラインだけが文字列("0,0,8,8" / "x,z;x,z")から変換する。書式違いは終了コード 2。
    /// </summary>
    public class CliArrayArgumentsTests
    {
        [Fact]
        public void Parser_AcceptsCommaSpaceAndJson()
        {
            Assert.Equal(new[] { 0, 0, 64, 64 }, CliValueParser.Int32Array("0,0,64,64"));
            Assert.Equal(new[] { 0, 0, 64, 64 }, CliValueParser.Int32Array(" 0 0, 64 ,64 "));
            Assert.Equal(new[] { 1, -2 }, CliValueParser.Int32Array("[1, -2]"));
            Assert.Equal(new[] { 1.0, 2.5, -3.0 }, CliValueParser.DoubleArray("1,2.5,-3"));
            Assert.Equal(new[] { 1.5 }, CliValueParser.DoubleArray("[1.5]"));

            double[][] points = CliValueParser.DoubleArrayList("0,0,0; 10,0,5");
            Assert.Equal(2, points.Length);
            Assert.Equal(new[] { 10.0, 0.0, 5.0 }, points[1]);
            Assert.Equal(new[] { 120.5, 64.0 }, CliValueParser.DoubleArrayList("[[120.5,64],[200,80]]")[0]);

            Assert.Throws<FormatException>(() => CliValueParser.Int32Array("0,a,2,3"));
            Assert.Throws<FormatException>(() => CliValueParser.Int32Array("1.5"));
            Assert.Throws<FormatException>(() => CliValueParser.DoubleArray("[1, oops]"));
            Assert.Throws<FormatException>(() => CliValueParser.DoubleArrayList("1,2;x,4"));
        }

        [Fact]
        public void ContractAndSchema_UseArrays()
        {
            IReadOnlyDictionary<string, IOperationBinding> bindings = CliAdapter.CollectBindings(new[] { typeof(OperationAttribute).Assembly });
            Assert.Equal(ParameterKind.Int32Array, bindings["terrain.paint"].Parameters.Single(p => p.PropertyName == "Rect").Kind);
            Assert.Equal(ParameterKind.DoubleArrayList, bindings["terrain.sample"].Parameters.Single(p => p.PropertyName == "Points").Kind);
            Assert.Equal(ParameterKind.DoubleArray, bindings["terrain.volume"].Parameters.Single(p => p.PropertyName == "Center").Kind);
            Assert.Equal(ParameterKind.DoubleArrayList, bindings["terrain.spline"].Parameters.Single(p => p.PropertyName == "Points").Kind);
            Assert.Equal(ParameterKind.Int32Array, bindings["bake-placement"].Parameters.Single(p => p.PropertyName == "Region").Kind);

            // MCP / JSON-RPC から見える入力スキーマも配列(AI は文字列の書式を覚えなくてよい)。
            OperationCatalog catalog = OperationCatalog.From(typeof(OperationAttribute).Assembly);
            catalog.TryGet("terrain.paint", out OperationDescriptor paint);
            JsonNode rect = OperationSchema.InputSchema(paint)["properties"]!["rect"]!;
            Assert.Contains("array", rect.ToJsonString());
            Assert.Contains("integer", rect.ToJsonString());

            // JSON の配列がそのまま request になる。
            var request = (TerrainSplineRequest)JsonSerializer.Deserialize(
                "{\"kind\":\"road\",\"points\":[[0,0,0],[10,0,5]],\"widthScales\":[1,1.5]}", typeof(TerrainSplineRequest), OperationSchema.Json)!;
            Assert.Equal(2, request.Points!.Length);
            Assert.Equal(5.0, request.Points[1][2]);
            Assert.Equal(new[] { 1.0, 1.5 }, request.WidthScales);
        }

        private static (RootCommand Root, MemoryStream Stdout, List<object> Requests) Cli()
        {
            var requests = new List<object>();
            var stdout = new MemoryStream();
            OperationCatalog catalog = OperationCatalog.From(typeof(OperationAttribute).Assembly);
            IReadOnlyDictionary<string, IOperationBinding> bindings = CliAdapter.CollectBindings(new[] { typeof(OperationAttribute).Assembly });
            var root = new RootCommand("test");
            CliAdapter.Populate(root, catalog, bindings, (d, r) =>
            {
                requests.Add(r);
                return Task.FromResult(OperationOutcome.Success(d, null, Array.Empty<OperationDiagnostic>()));
            }, new CliOutput(true, stdout));
            return (root, stdout, requests);
        }

        [Fact]
        public async Task Cli_ConvertsTextToArrays()
        {
            (RootCommand root, _, List<object> requests) = Cli();

            Assert.Equal(0, await root.Parse(new[] { "terrain", "paint", "/Game/T", "Density", "--value", "0.5", "--rect", "0,0,8,8" }).InvokeAsync());
            var paint = Assert.IsType<TerrainPaintRequest>(requests[^1]);
            Assert.Equal(new[] { 0, 0, 8, 8 }, paint.Rect);

            Assert.Equal(0, await root.Parse(new[] { "terrain", "sample", "/Game/T", "120.5,64;200,80", "--translation", "0,7,0" }).InvokeAsync());
            var sample = Assert.IsType<TerrainSampleRequest>(requests[^1]);
            Assert.Equal(2, sample.Points.Length);
            Assert.Equal(new[] { 200.0, 80.0 }, sample.Points[1]);
            Assert.Equal(new[] { 0.0, 7.0, 0.0 }, sample.Translation);

            // 省略した配列は null のまま(= 全域・既定)。
            Assert.Equal(0, await root.Parse(new[] { "terrain", "paint", "/Game/T", "Density", "--value", "1" }).InvokeAsync());
            Assert.Null(Assert.IsType<TerrainPaintRequest>(requests[^1]).Rect);
        }

        [Fact]
        public async Task Cli_BadArrayText_IsExitCode2_WithoutDispatch()
        {
            (RootCommand root, MemoryStream stdout, List<object> requests) = Cli();

            int exit = await root.Parse(new[] { "terrain", "paint", "/Game/T", "Density", "--rect", "0,0,x,8" }).InvokeAsync();

            Assert.Equal(OperationExitCode.InvalidArguments, exit);
            Assert.Empty(requests);
            JsonNode env = JsonNode.Parse(Encoding.UTF8.GetString(stdout.ToArray()))!;
            Assert.Equal("invalidArguments", (string)env["error"]!["kind"]!);
            Assert.Contains("--rect", (string)env["error"]!["message"]!);
        }
    }
}
