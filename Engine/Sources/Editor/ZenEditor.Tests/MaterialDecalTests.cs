using System.Linq;
using Xunit;
using ZenEditor.Material.Compiler;
using ZenEditor.Material.Model;
using ZenEditor.Material.Model.Nodes;

namespace ZenEditor.Tests
{
    /// <summary>
    /// デカールのマテリアル(Blend Mode = Decal。Docs/Design/Decal.md §3.1): 使えるピン、つないだ出力だけを書く印、
    /// 使えないピン・何も書かないグラフのエラー。cook(デカールの PS だけを焼く)は MaterialCookerTests。
    /// </summary>
    public sealed class MaterialDecalTests
    {
        private static SlangCompileResult Compile(MaterialGraph graph) => new SlangMaterialCompiler().Compile(graph);

        private static string Errors(SlangCompileResult r) => string.Join("; ", r.Diagnostics.Select(d => d.Message));

        private static MaterialGraph DecalGraph()
        {
            var graph = new MaterialGraph();
            graph.Output.BlendMode = MaterialBlendMode.Decal;
            return graph;
        }

        [Fact]
        public void UsablePins_AreColorRoughnessMetallicNormalAndAlpha()
        {
            MaterialOutputNode output = DecalGraph().Output;
            Assert.True(output.IsInputUsable(output.BaseColor));
            Assert.True(output.IsInputUsable(output.Roughness));
            Assert.True(output.IsInputUsable(output.Metallic));
            Assert.True(output.IsInputUsable(output.Normal));
            Assert.True(output.IsInputUsable(output.Alpha));
            Assert.False(output.IsInputUsable(output.Emissive));
            Assert.False(output.IsInputUsable(output.PositionOffset));
            Assert.False(output.IsInputUsable(output.OpacityMask));
            Assert.False(output.IsInputUsable(output.AmbientOcclusion));
            Assert.False(output.IsInputUsable(output.Absorption));
        }

        [Fact]
        public void ConnectedOutputs_DecideWhatIsWritten()
        {
            MaterialGraph graph = DecalGraph();
            var color = new Vector3Node { X = 0.2f, Y = 0.1f, Z = 0.05f };
            graph.Add(color);
            graph.Connect(color.Outputs[0], graph.Output.BaseColor);

            SlangCompileResult colorOnly = Compile(graph);
            Assert.False(colorOnly.HasErrors, Errors(colorOnly));
            Assert.Equal(MaterialBlendMode.Decal, colorOnly.BlendMode);
            Assert.Equal(DecalWrites.Color, colorOnly.DecalWrites);
            Assert.Contains("// BlendMode: Decal Writes: 1", colorOnly.Source);
            Assert.False(colorOnly.UsesVertexStage);

            var rough = new ConstantNode { Value = 0.8f };
            graph.Add(rough);
            graph.Connect(rough.Outputs[0], graph.Output.Roughness);
            SlangCompileResult colorAndRough = Compile(graph);
            Assert.Equal(DecalWrites.Color | DecalWrites.RoughnessMetallic, colorAndRough.DecalWrites);
            // 書く組が違う = PS が違う = 生成ソース(SourceHash)も違う。
            Assert.NotEqual(colorOnly.Source, colorAndRough.Source);
        }

        [Fact]
        public void NormalOnly_WritesNormal()
        {
            MaterialGraph graph = DecalGraph();
            var normal = new Vector3Node { X = 0.3f, Y = 0.0f, Z = 1.0f };
            graph.Add(normal);
            graph.Connect(normal.Outputs[0], graph.Output.Normal);
            SlangCompileResult r = Compile(graph);
            Assert.False(r.HasErrors, Errors(r));
            Assert.Equal(DecalWrites.Normal, r.DecalWrites);
        }

        [Fact]
        public void UnusablePinConnected_IsAnError()
        {
            MaterialGraph graph = DecalGraph();
            var color = new Vector3Node { X = 1.0f, Y = 1.0f, Z = 1.0f };
            graph.Add(color);
            graph.Connect(color.Outputs[0], graph.Output.BaseColor);
            graph.Connect(color.Outputs[0], graph.Output.Emissive);
            SlangCompileResult r = Compile(graph);
            Assert.True(r.HasErrors);
            Assert.Contains(r.Diagnostics, d => d.Message.Contains("Emissive"));
        }

        [Fact]
        public void NothingWritten_IsAnError()
        {
            MaterialGraph graph = DecalGraph();
            var alpha = new ConstantNode { Value = 0.5f };
            graph.Add(alpha);
            graph.Connect(alpha.Outputs[0], graph.Output.Alpha); // 不透明度だけ = 何も書かない
            SlangCompileResult r = Compile(graph);
            Assert.True(r.HasErrors);
            Assert.Contains(r.Diagnostics, d => d.Message.Contains("何も書きません"));
        }

        [Fact]
        public void ShadingModelOtherThanDefault_IsAnError()
        {
            MaterialGraph graph = DecalGraph();
            var color = new Vector3Node { X = 1.0f, Y = 1.0f, Z = 1.0f };
            graph.Add(color);
            graph.Connect(color.Outputs[0], graph.Output.BaseColor);
            graph.Output.ShadingModel = MaterialShadingModel.ClearCoat;
            Assert.True(Compile(graph).HasErrors);
        }
    }
}
