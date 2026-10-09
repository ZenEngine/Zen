using System;
using System.Collections.Generic;
using System.Linq;
using Xunit;
using ZenEditor.Core.Assets;
using ZenEditor.Material.Compiler;
using ZenEditor.Material.Model;
using ZenEditor.Material.Model.Nodes;

namespace ZenEditor.Tests
{
    /// <summary>
    /// TextureCube Sample ノード(キューブテクスチャを方向で引く。UeSceneComparison_Findings.md F-023 の室内キューブマップ)。
    /// 生成コードの関数・欄の次元・2D との取り違えのエラー・slangc 検証。
    /// </summary>
    public sealed class MaterialTextureCubeNodeTests
    {
        private static SlangCompileResult Compile(MaterialGraph graph) => new SlangMaterialCompiler().Compile(graph);

        private static string Errors(SlangCompileResult r) => string.Join("; ", r.Diagnostics.Select(d => d.Message));

        private static TextureCubeSampleNode NewCube(Guid id) => new()
        {
            Texture = (HardAssetId<TextureCubeAsset>)new AssetId(0x0102030405060708UL, 0x1112131415161718UL),
            ParameterId = id,
        };

        [Fact]
        public void SurfaceSamplesByDirectionAndRecordsCubeDimension()
        {
            var graph = new MaterialGraph();
            var view = new ViewDirectionNode();
            TextureCubeSampleNode cube = NewCube(Guid.NewGuid());
            graph.Add(view);
            graph.Add(cube);
            graph.Connect(view.Outputs[0], cube.Inputs[0]);
            graph.Connect(cube.Outputs[1], graph.Output.Emissive); // RGB

            SlangCompileResult r = Compile(graph);

            Assert.False(r.HasErrors, Errors(r));
            Assert.Contains("sampleBindlessCube(params.t0, ctx.viewDirWS)", r.Source);
            MaterialTextureBinding binding = Assert.Single(r.Textures);
            Assert.Equal(MaterialTextureDimension.Cube, binding.Dimension);
            Assert.Equal(MaterialTextureKind.Color, binding.Kind); // Auto = Color
        }

        [Fact]
        public void UnconnectedDirectionUsesPlusZAndVertexStageUsesMipZero()
        {
            var graph = new MaterialGraph();
            TextureCubeSampleNode cube = NewCube(Guid.NewGuid());
            graph.Add(cube);
            graph.Connect(cube.Outputs[1], graph.Output.PositionOffset);

            SlangCompileResult r = Compile(graph);

            Assert.False(r.HasErrors, Errors(r));
            Assert.Contains("sampleBindlessCubeLevel0(params.t0, ", r.Source); // 頂点段 = mip 0
            Assert.DoesNotContain("sampleBindlessCube(params", r.Source);
        }

        [Fact]
        public void SameParameterAs2DAndCubeIsAnError()
        {
            Guid shared = Guid.NewGuid();
            var graph = new MaterialGraph();
            TextureCubeSampleNode cube = NewCube(shared);
            var sample = new TextureSampleNode { ParameterId = shared };
            var mul = new MultiplyNode();
            graph.Add(cube);
            graph.Add(sample);
            graph.Add(mul);
            graph.Connect(cube.Outputs[1], mul.Inputs[0]);
            graph.Connect(sample.Outputs[1], mul.Inputs[1]);
            graph.Connect(mul.Outputs[0], graph.Output.BaseColor);

            SlangCompileResult r = Compile(graph);

            Assert.True(r.HasErrors);
            Assert.Contains(r.Diagnostics, d => d.Message.Contains("2D とキューブ"));
        }

        [Fact]
        public void NonFloat3DirectionIsAnError()
        {
            var graph = new MaterialGraph();
            var uv = new TextureCoordinateNode();
            TextureCubeSampleNode cube = NewCube(Guid.NewGuid());
            graph.Add(uv);
            graph.Add(cube);
            graph.Connect(uv.Outputs[0], cube.Inputs[0]); // Float2
            graph.Connect(cube.Outputs[1], graph.Output.BaseColor);

            Assert.True(Compile(graph).HasErrors);
        }

        // 生成コードが ZenMaterial の sampleBindlessCube* と実際に噛み合う(表面と頂点段)。slangc で検証する(無ければ失敗)。
        [Fact]
        public void GraphUsingCubeSamplePassesSlangValidation()
        {
            var graph = new MaterialGraph();
            var view = new ViewDirectionNode();
            TextureCubeSampleNode surface = NewCube(Guid.NewGuid());
            TextureCubeSampleNode vertex = NewCube(Guid.NewGuid());
            graph.Add(view);
            graph.Add(surface);
            graph.Add(vertex);
            graph.Connect(view.Outputs[0], surface.Inputs[0]);
            graph.Connect(surface.Outputs[1], graph.Output.Emissive);
            graph.Connect(vertex.Outputs[1], graph.Output.PositionOffset);

            SlangCompileResult compiled = Compile(graph);
            Assert.False(compiled.HasErrors, Errors(compiled));
            var validator = new SlangValidator();
            Assert.True(validator.IsAvailable, "slangc が見つからない(Setup で配置される)");
            IReadOnlyList<MaterialDiagnostic> diagnostics = validator.Validate(compiled);
            Assert.DoesNotContain(diagnostics, d => d.Severity == DiagnosticSeverity.Error);
            Assert.DoesNotContain(diagnostics, d => d.Message.StartsWith("検証に失敗"));
        }
    }
}
