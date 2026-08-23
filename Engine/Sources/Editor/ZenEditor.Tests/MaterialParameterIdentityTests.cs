using System;
using System.Linq;
using Xunit;
using ZenEditor.Material;
using ZenEditor.Material.Compiler;
using ZenEditor.Material.Model;
using ZenEditor.Material.Model.Nodes;
using ZenEditor.MaterialEditor.ViewModels;

namespace ZenEditor.Tests
{
    /// <summary>
    /// パラメータの同一性 = Guid、表示名 = 副索引、という分離の不変条件。
    /// リネームがどこにも波及しないこと・Guid 導入前のアセットが決定的に移行されることを固定する。
    /// </summary>
    public sealed class MaterialParameterIdentityTests
    {
        // ===== 決定的シード移行 =====

        [Fact]
        public void LegacyGraph_WithoutParameterId_IsSeededDeterministically()
        {
            // Guid 導入前のアセット相当 = ParameterId が未採番(Empty)のノード。
            // 保存 → 復元を 2 回通しても同じ Guid になる(= 再保存を強制しなくてよい)。
            static Guid LoadOnce()
            {
                var graph = new MaterialGraph();
                var p = new ScalarParameterNode { ParameterName = "Roughness", Value = 0.5f };
                Assert.Equal(Guid.Empty, p.ParameterId); // ctor では採番しない
                graph.Add(p);
                graph.Connect(p.Outputs[0], graph.Output.BaseColor);

                MaterialGraph restored = MaterialGraphDocument.FromGraph(graph).ToGraph();
                return restored.Nodes.OfType<ScalarParameterNode>().Single().ParameterId;
            }

            Guid first = LoadOnce();
            Guid second = LoadOnce();

            Assert.NotEqual(Guid.Empty, first);
            Assert.Equal(first, second);
            Assert.Equal(MaterialParameterIds.Seed("scalar", "Roughness"), first);
        }

        [Fact]
        public void Seed_IsStableAndSeparatedByKind()
        {
            // 同名でもスカラとテクスチャは別パラメータ。種別で名前空間を分ける。
            Assert.Equal(MaterialParameterIds.Seed("scalar", "X"), MaterialParameterIds.Seed("scalar", "X"));
            Assert.NotEqual(MaterialParameterIds.Seed("scalar", "X"), MaterialParameterIds.Seed("texture", "X"));
            Assert.NotEqual(MaterialParameterIds.Seed("scalar", "X"), MaterialParameterIds.Seed("vector", "X"));
            Assert.NotEqual(MaterialParameterIds.Seed("texture", "X"), MaterialParameterIds.Seed("vector", "X"));
            Assert.NotEqual(MaterialParameterIds.Seed("scalar", "X"), MaterialParameterIds.Seed("scalar", "Y"));
        }

        [Fact]
        public void Normalize_AssignsVectorParameterNode()
        {
            // VectorParameterNode も IParameterNode 経由で採番される(kind="vector" の名前空間)。
            var graph = new MaterialGraph();
            var p = new VectorParameterNode { ParameterName = "Tint" };
            Assert.Equal(Guid.Empty, p.ParameterId);
            graph.Add(p);

            MaterialGraph restored = MaterialGraphDocument.FromGraph(graph).ToGraph();
            Guid id = restored.Nodes.OfType<VectorParameterNode>().Single().ParameterId;
            Assert.Equal(MaterialParameterIds.Seed("vector", "Tint"), id);
        }

        [Fact]
        public void Seed_IsRfc4122Version5()
        {
            // 版/バリアントのビットが規格どおり = 他ツールが読んでも v5 の名前ベース UUID として解釈できる。
            byte[] bytes = MaterialParameterIds.Seed("scalar", "Roughness").ToByteArray(bigEndian: true);
            Assert.Equal(0x50, bytes[6] & 0xF0);
            Assert.Equal(0x80, bytes[8] & 0xC0);
        }

        [Fact]
        public void SeededId_SurvivesRename()
        {
            // 一度採番されたら名前から独立する — リネームしても Guid は動かない(これが目的)。
            var graph = new MaterialGraph();
            var p = new ScalarParameterNode { ParameterName = "Roughness" };
            graph.Add(p);
            graph.Connect(p.Outputs[0], graph.Output.BaseColor);

            MaterialGraph loaded = MaterialGraphDocument.FromGraph(graph).ToGraph();
            var node = loaded.Nodes.OfType<ScalarParameterNode>().Single();
            Guid seeded = node.ParameterId;

            node.ParameterName = "SurfaceRoughness";
            MaterialGraph reloaded = MaterialGraphDocument.FromGraph(loaded).ToGraph();

            Assert.Equal(seeded, reloaded.Nodes.OfType<ScalarParameterNode>().Single().ParameterId);
            Assert.NotEqual(MaterialParameterIds.Seed("scalar", "SurfaceRoughness"), seeded);
        }

        [Fact]
        public void ParameterId_RoundTripsThroughDocument()
        {
            var graph = new MaterialGraph();
            var p = new ScalarParameterNode { ParameterName = "A", ParameterId = Guid.NewGuid() };
            var tex = new TextureSampleNode { ParameterName = "B", ParameterId = Guid.NewGuid() };
            graph.Add(p);
            graph.Add(tex);
            graph.Connect(p.Outputs[0], graph.Output.Roughness);
            graph.Connect(tex.Outputs.Single(o => o.Name == "RGB"), graph.Output.BaseColor);

            MaterialGraph restored = MaterialGraphDocument.FromGraph(graph).ToGraph();

            Assert.Equal(p.ParameterId, restored.Nodes.OfType<ScalarParameterNode>().Single().ParameterId);
            Assert.Equal(tex.ParameterId, restored.Nodes.OfType<TextureSampleNode>().Single().ParameterId);
        }

        // ===== 同一性は Guid(表示名ではない)=====

        [Fact]
        public void SameName_DifferentIds_AreDistinctParameters()
        {
            // 表示名が同じでも Guid が違えば別パラメータ = 別フィールド。
            var graph = new MaterialGraph();
            var a = new ScalarParameterNode { ParameterName = "Dup", ParameterId = Guid.NewGuid(), Value = 0.1f };
            var b = new ScalarParameterNode { ParameterName = "Dup", ParameterId = Guid.NewGuid(), Value = 0.2f };
            var add = new AddNode();
            graph.Add(a);
            graph.Add(b);
            graph.Add(add);
            graph.Connect(a.Outputs[0], add.Inputs[0]);
            graph.Connect(b.Outputs[0], add.Inputs[1]);
            graph.Connect(add.Outputs[0], graph.Output.BaseColor);

            SlangCompileResult r = new SlangMaterialCompiler().Compile(graph);

            Assert.Equal(2, r.Parameters.Count);
            Assert.Equal(new[] { a.ParameterId, b.ParameterId }, r.Parameters.Select(p => p.Id));
            // 表示名は名前引き API の副索引なので、重複は警告として可視化する(エラーではない)。
            Assert.False(r.HasErrors);
            Assert.Contains(r.Diagnostics, d =>
                d.Severity == DiagnosticSeverity.Warning && d.Message.Contains("Dup"));
        }

        [Fact]
        public void SameId_AcrossNodes_CollapsesToOneField()
        {
            // 同じ Guid = 同じパラメータの 2 個目の参照 → 1 フィールドへ集約。
            Guid shared = Guid.NewGuid();
            var graph = new MaterialGraph();
            var a = new ScalarParameterNode { ParameterName = "Shared", ParameterId = shared };
            var b = new ScalarParameterNode { ParameterName = "Shared", ParameterId = shared };
            var add = new AddNode();
            graph.Add(a);
            graph.Add(b);
            graph.Add(add);
            graph.Connect(a.Outputs[0], add.Inputs[0]);
            graph.Connect(b.Outputs[0], add.Inputs[1]);
            graph.Connect(add.Outputs[0], graph.Output.BaseColor);

            SlangCompileResult r = new SlangMaterialCompiler().Compile(graph);

            Assert.Single(r.Parameters);
            Assert.Equal(shared, r.Parameters[0].Id);
            Assert.DoesNotContain(r.Diagnostics, d => d.Severity == DiagnosticSeverity.Warning);
        }

        [Fact]
        public void CompileArtifact_CarriesParameterIds()
        {
            var graph = new MaterialGraph();
            var p = new ScalarParameterNode { ParameterName = "Rough", ParameterId = Guid.NewGuid() };
            var tex = new TextureSampleNode { ParameterName = "Albedo", ParameterId = Guid.NewGuid() };
            graph.Add(p);
            graph.Add(tex);
            graph.Connect(p.Outputs[0], graph.Output.Roughness);
            graph.Connect(tex.Outputs.Single(o => o.Name == "RGB"), graph.Output.BaseColor);

            var asset = new MaterialAsset();
            SlangCompileResult r = new SlangMaterialCompiler().Compile(graph);
            asset.CaptureCompileResult(graph, r, hasErrors: false);

            Assert.Equal(p.ParameterId, Assert.Single(asset.Compiled.Parameters).Id);
            Assert.Equal(tex.ParameterId, Assert.Single(asset.Compiled.Textures).Id);
        }

        // ===== 採番の経路 =====

        [Fact]
        public void NodeCatalog_MintsDistinctIdsForEachNewNode()
        {
            // 既定名のまま 2 個追加しても別パラメータ(決定的シード経路に落ちて潰れない)。
            Func<MaterialNode> create = NodeCatalog.Entries.Single(e => e.DisplayName == "Scalar Parameter").Create;

            var first = (ScalarParameterNode)create();
            var second = (ScalarParameterNode)create();

            Assert.NotEqual(Guid.Empty, first.ParameterId);
            Assert.NotEqual(first.ParameterId, second.ParameterId);
            Assert.Equal(first.ParameterName, second.ParameterName); // 名前は既定のまま同じ
        }

        [Fact]
        public void Paste_MintsNewId_ButKeepsEditableValues()
        {
            // 貼り付けは「同じパラメータの 2 個目の参照」ではなく別パラメータ = 新しい Guid。
            // 表示名や値といった編集対象は引き継ぐ。
            Func<MaterialNode> create = NodeCatalog.Entries.Single(e => e.DisplayName == "Scalar Parameter").Create;
            var src = (ScalarParameterNode)create();
            src.ParameterName = "Tint";
            src.Value = 0.75f;

            var graph = new MaterialGraph();
            graph.Add(src);
            var vm = new MaterialGraphViewModel(graph, validator: null, undo: null, asset: null)
            {
                // required(注入漏れをコンパイル時に検出する設計)。テストはサービス無しを明示。
                AssetEditor = new ZenEditor.DetailPanel.AssetReferencePropertyEditor(null, null, null, null, null, null),
            };

            var data = new MaterialClipboardData();
            data.Nodes.Add(src);
            MaterialClipboard.Data = data;
            vm.PasteAt(new Avalonia.Point(100, 100));

            var pasted = graph.Nodes.OfType<ScalarParameterNode>().Single(n => !ReferenceEquals(n, src));
            Assert.NotEqual(Guid.Empty, pasted.ParameterId);
            Assert.NotEqual(src.ParameterId, pasted.ParameterId);
            Assert.Equal("Tint", pasted.ParameterName);
            Assert.Equal(0.75f, pasted.Value);
        }
    }
}
