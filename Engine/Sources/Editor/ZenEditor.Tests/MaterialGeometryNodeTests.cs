using System.Linq;
using Xunit;
using ZenEditor.Material.Compiler;
using ZenEditor.Material.Model;
using ZenEditor.Material.Model.Nodes;

namespace ZenEditor.Tests
{
    /// <summary>
    /// World Position / View Direction / Vertex Normal ノード(UE のシーン比較で必要になった幾何ノード。
    /// Docs/Design/UeSceneComparison_Findings.md F-020)と、レイトレの焼き用の「読んだ文脈」の印(RtSurfaceBake.md §5)。
    /// </summary>
    public sealed class MaterialGeometryNodeTests
    {
        [Fact]
        public void WorldPosition_EmitsContextPositionAndIsRecorded()
        {
            var graph = new MaterialGraph();
            var position = new WorldPositionNode();
            var frac = new FracNode();
            graph.Add(position);
            graph.Add(frac);
            graph.Connect(position.Outputs[0], frac.Inputs[0]);
            graph.Connect(frac.Outputs[0], graph.Output.BaseColor);

            SlangCompileResult r = new SlangMaterialCompiler().Compile(graph);

            Assert.False(r.HasErrors, string.Join("; ", r.Diagnostics.Select(d => d.Message)));
            Assert.Contains("frac(ctx.positionWS)", r.Source);
            Assert.True(r.ContextReads.HasFlag(SurfaceContextReads.WorldPosition));
            Assert.False(r.ContextReads.HasFlag(SurfaceContextReads.ViewDirection));
        }

        [Fact]
        public void FresnelFromViewDirectionAndVertexNormal()
        {
            // pow(1 - |dot(視線, 頂点法線)|, 3) を粗さへ(UE のガラスの不透明度と同じ形)
            var graph = new MaterialGraph();
            var view = new ViewDirectionNode();
            var normal = new VertexNormalNode();
            var dot = new DotNode();
            var abs = new AbsNode();
            var oneMinus = new OneMinusNode();
            var power = new PowerNode();
            foreach (MaterialNode n in new MaterialNode[] { view, normal, dot, abs, oneMinus, power })
            {
                graph.Add(n);
            }
            graph.Connect(view.Outputs[0], dot.Inputs[0]);
            graph.Connect(normal.Outputs[0], dot.Inputs[1]);
            graph.Connect(dot.Outputs[0], abs.Inputs[0]);
            graph.Connect(abs.Outputs[0], oneMinus.Inputs[0]);
            graph.Connect(oneMinus.Outputs[0], power.Inputs[0]);
            graph.Connect(power.Outputs[0], graph.Output.Roughness);

            SlangCompileResult r = new SlangMaterialCompiler().Compile(graph);

            Assert.False(r.HasErrors, string.Join("; ", r.Diagnostics.Select(d => d.Message)));
            Assert.Contains("ctx.viewDirWS", r.Source);
            Assert.Contains("ctx.normalWS", r.Source);
            Assert.True(r.ContextReads.HasFlag(SurfaceContextReads.ViewDirection));
            Assert.True(r.ContextReads.HasFlag(SurfaceContextReads.Normal));
        }

        [Fact]
        public void MaskMayUseWorldPositionButNotViewDirection()
        {
            // World Position はマスクで使える(VisBuffer のマスクの頂点が位置を運ぶ)
            var ok = new MaterialGraph();
            ok.Output.BlendMode = MaterialBlendMode.Masked;
            var position = new WorldPositionNode();
            var length2 = new DotNode(); // マスクは 1 成分なので |p|^2 にしてから
            var frac = new FracNode();
            ok.Add(position);
            ok.Add(length2);
            ok.Add(frac);
            ok.Connect(position.Outputs[0], length2.Inputs[0]);
            ok.Connect(position.Outputs[0], length2.Inputs[1]);
            ok.Connect(length2.Outputs[0], frac.Inputs[0]);
            ok.Connect(frac.Outputs[0], ok.Output.OpacityMask);
            SlangCompileResult okResult = new SlangMaterialCompiler().Compile(ok);
            Assert.False(okResult.HasErrors, string.Join("; ", okResult.Diagnostics.Select(d => d.Message)));

            // View Direction はマスクでエラー(影の段では視点が定まらない)
            var bad = new MaterialGraph();
            bad.Output.BlendMode = MaterialBlendMode.Masked;
            var view = new ViewDirectionNode();
            var dot = new DotNode();
            bad.Add(view);
            bad.Add(dot);
            bad.Connect(view.Outputs[0], dot.Inputs[0]);
            bad.Connect(view.Outputs[0], dot.Inputs[1]);
            bad.Connect(dot.Outputs[0], bad.Output.OpacityMask);
            SlangCompileResult badResult = new SlangMaterialCompiler().Compile(bad);
            Assert.True(badResult.HasErrors);
            Assert.Contains(badResult.Diagnostics, d => d.Message.Contains("View Direction") && d.Message.Contains("Opacity Mask"));
        }

        [Fact]
        public void GeometryNodesAreRejectedInPositionOffset()
        {
            var graph = new MaterialGraph();
            var position = new WorldPositionNode();
            graph.Add(position);
            graph.Connect(position.Outputs[0], graph.Output.PositionOffset);

            SlangCompileResult r = new SlangMaterialCompiler().Compile(graph);

            Assert.True(r.HasErrors);
            Assert.Contains(r.Diagnostics, d => d.Message.Contains("World Position") && d.Message.Contains("頂点段"));
        }

        [Fact]
        public void ContextReadsRecordTimeVertexColorAndUvButNotTheVertexStage()
        {
            // Time は WPO(頂点段)でだけ使い、表面では頂点カラーと UV1 を読む → Time は印に入らない
            var graph = new MaterialGraph();
            var time = new TimeNode();
            var color = new VertexColorNode();
            var uv1 = new TextureCoordinateNode { CoordinateIndex = TextureCoordinateIndex.UV1 };
            var mul = new MultiplyNode();
            foreach (MaterialNode n in new MaterialNode[] { time, color, uv1, mul })
            {
                graph.Add(n);
            }
            graph.Connect(time.Outputs[0], graph.Output.PositionOffset);
            graph.Connect(color.Outputs[0], mul.Inputs[0]);
            graph.Connect(uv1.Outputs[0], mul.Inputs[1]);
            graph.Connect(mul.Outputs[0], graph.Output.BaseColor);

            SlangCompileResult r = new SlangMaterialCompiler().Compile(graph);

            Assert.True(r.ContextReads.HasFlag(SurfaceContextReads.VertexColor));
            Assert.True(r.ContextReads.HasFlag(SurfaceContextReads.Uv1));
            Assert.False(r.ContextReads.HasFlag(SurfaceContextReads.Time), "頂点段の Time は表面の印に入れない");
        }
    }
}
