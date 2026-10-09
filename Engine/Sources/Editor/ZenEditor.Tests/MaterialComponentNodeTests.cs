using System.Collections.Generic;
using System.Linq;
using Xunit;
using ZenEditor.Material.Compiler;
using ZenEditor.Material.Model;
using ZenEditor.Material.Model.Nodes;

namespace ZenEditor.Tests
{
    /// <summary>
    /// 丸め・剰余・段差と、成分の取り出し・結合のノード(Docs/Design/UeSceneComparison_Findings.md F-023: 窓の室内表現に要る計算)。
    /// 生成コードの形と型、範囲外の指定のエラー、実際に DXIL まで焼けること。
    /// </summary>
    public sealed class MaterialComponentNodeTests
    {
        private static SlangCompileResult Compile(MaterialGraph graph) => new SlangMaterialCompiler().Compile(graph);

        [Fact]
        public void RoundingAndStepNodesEmitTheirFunctions()
        {
            var graph = new MaterialGraph();
            var uv = new TextureCoordinateNode();
            var floor = new FloorNode();
            var ceil = new CeilNode();
            var fmod = new FmodNode();
            var step = new StepNode();
            foreach (MaterialNode n in new MaterialNode[] { uv, floor, ceil, fmod, step })
            {
                graph.Add(n);
            }
            graph.Connect(uv.Outputs[0], floor.Inputs[0]);
            graph.Connect(floor.Outputs[0], ceil.Inputs[0]);
            graph.Connect(ceil.Outputs[0], fmod.Inputs[0]);
            graph.Connect(fmod.Outputs[0], step.Inputs[1]);
            var mask = new ComponentMaskNode { R = true, G = false };
            graph.Add(mask);
            graph.Connect(step.Outputs[0], mask.Inputs[0]);
            graph.Connect(mask.Outputs[0], graph.Output.Roughness);

            SlangCompileResult r = Compile(graph);

            Assert.False(r.HasErrors, string.Join("; ", r.Diagnostics.Select(d => d.Message)));
            Assert.Contains("floor(", r.Source);
            Assert.Contains("ceil(", r.Source);
            Assert.Contains("fmod(", r.Source);
            Assert.Contains("step(", r.Source);
        }

        [Fact]
        public void ComponentMaskPicksComponentsInOrderAndRejectsMissingOnes()
        {
            var graph = new MaterialGraph();
            var color = new Vector3Node { X = 0.1f, Y = 0.2f, Z = 0.3f };
            var mask = new ComponentMaskNode { R = false, G = true, B = true };
            var append = new AppendNode();
            var scalar = new ConstantNode { Value = 0.5f };
            foreach (MaterialNode n in new MaterialNode[] { color, mask, append, scalar })
            {
                graph.Add(n);
            }
            graph.Connect(color.Outputs[0], mask.Inputs[0]);   // .gb = Float2
            graph.Connect(mask.Outputs[0], append.Inputs[0]);
            graph.Connect(scalar.Outputs[0], append.Inputs[1]); // Float2 + Float1 = Float3
            graph.Connect(append.Outputs[0], graph.Output.BaseColor);

            SlangCompileResult r = Compile(graph);
            Assert.False(r.HasErrors, string.Join("; ", r.Diagnostics.Select(d => d.Message)));
            Assert.Contains(".gb", r.Source);
            Assert.Contains("float3(", r.Source);

            // Float3 から A は取れない。何も選ばないのもエラー。
            var bad = new MaterialGraph();
            var v3 = new Vector3Node();
            var badMask = new ComponentMaskNode { R = false, G = false, B = false, A = true };
            bad.Add(v3);
            bad.Add(badMask);
            bad.Connect(v3.Outputs[0], badMask.Inputs[0]);
            bad.Connect(badMask.Outputs[0], bad.Output.Roughness);
            Assert.True(Compile(bad).HasErrors);

            var none = new MaterialGraph();
            var v3b = new Vector3Node();
            var emptyMask = new ComponentMaskNode { R = false, G = false };
            none.Add(v3b);
            none.Add(emptyMask);
            none.Connect(v3b.Outputs[0], emptyMask.Inputs[0]);
            none.Connect(emptyMask.Outputs[0], none.Output.Roughness);
            Assert.True(Compile(none).HasErrors);
        }

        [Fact]
        public void AppendRejectsMoreThanFourComponents()
        {
            var graph = new MaterialGraph();
            var a = new Vector3Node();
            var b = new Vector2Node();
            var append = new AppendNode();
            foreach (MaterialNode n in new MaterialNode[] { a, b, append })
            {
                graph.Add(n);
            }
            graph.Connect(a.Outputs[0], append.Inputs[0]);
            graph.Connect(b.Outputs[0], append.Inputs[1]);
            graph.Connect(append.Outputs[0], graph.Output.Roughness);
            Assert.True(Compile(graph).HasErrors);
        }

        // 生成コードが実際の Slang として通る(スカラの .r・Append の float3(float2, float) など)。slangc で検証する(無ければ失敗 = 黙って飛ばさない)。
        [Fact]
        public void GraphUsingAllNewNodesPassesSlangValidation()
        {
            var graph = new MaterialGraph();
            var uv = new TextureCoordinateNode();
            var mask = new ComponentMaskNode { R = true, G = false };   // Float2 → .r = Float1
            var floor = new FloorNode();
            var fmod = new FmodNode();
            var step = new StepNode();
            var scalarMask = new ComponentMaskNode { R = true, G = false }; // スカラ → .r
            var append = new AppendNode();
            var append2 = new AppendNode();
            var ceil = new CeilNode();
            foreach (MaterialNode n in new MaterialNode[] { uv, mask, floor, fmod, step, scalarMask, append, append2, ceil })
            {
                graph.Add(n);
            }
            graph.Connect(uv.Outputs[0], mask.Inputs[0]);
            graph.Connect(mask.Outputs[0], floor.Inputs[0]);
            graph.Connect(floor.Outputs[0], fmod.Inputs[0]);
            graph.Connect(fmod.Outputs[0], step.Inputs[1]);
            graph.Connect(step.Outputs[0], scalarMask.Inputs[0]);
            graph.Connect(uv.Outputs[0], ceil.Inputs[0]);
            graph.Connect(ceil.Outputs[0], append.Inputs[0]);          // Float2
            graph.Connect(scalarMask.Outputs[0], append.Inputs[1]);    // + Float1 = Float3
            graph.Connect(append.Outputs[0], graph.Output.BaseColor);

            SlangCompileResult compiled = Compile(graph);
            Assert.False(compiled.HasErrors, string.Join("; ", compiled.Diagnostics.Select(d => d.Message)));
            var validator = new SlangValidator();
            Assert.True(validator.IsAvailable, "slangc が見つからない(Setup で配置される)");
            IReadOnlyList<MaterialDiagnostic> diagnostics = validator.Validate(compiled);
            Assert.DoesNotContain(diagnostics, d => d.Severity == DiagnosticSeverity.Error);
            // 検証器の起動・一時ファイルの失敗は Warning で返る(= 検証していない)。それも失敗にする。
            Assert.DoesNotContain(diagnostics, d => d.Message.StartsWith("検証に失敗"));
        }
    }
}
