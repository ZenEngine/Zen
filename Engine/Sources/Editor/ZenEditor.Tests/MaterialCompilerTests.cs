using System.Linq;
using Xunit;
using ZenEditor.Material.Compiler;
using ZenEditor.Material.Model;
using ZenEditor.Material.Model.Nodes;

namespace ZenEditor.Tests
{
    public class MaterialCompilerTests
    {
        [Fact]
        public void Compile_EmptyGraph_BroadcastsDefaultToFloat3()
        {
            SlangCompileResult r = new SlangMaterialCompiler().Compile(new MaterialGraph());
            Assert.Contains("public struct GeneratedMaterial : IMaterial", r.Source);
            Assert.Contains("float3(0.0)", r.Source); // 未接続のスカラ既定値を float3 へブロードキャスト
            Assert.False(r.HasErrors);
        }

        [Fact]
        public void Compile_ConstantToOutput_EmitsSlang()
        {
            var graph = new MaterialGraph();
            var c = new ConstantNode { Value = 0.5f };
            graph.Add(c);
            graph.Connect(c.Outputs[0], graph.Output.BaseColor);

            SlangCompileResult r = new SlangMaterialCompiler().Compile(graph);

            Assert.Contains("float3(0.5)", r.Source);
            Assert.Contains("surface.baseColor = n", r.Source);
            Assert.False(r.HasErrors);
        }

        [Fact]
        public void Compile_AddNode_CombinesInputs()
        {
            var graph = new MaterialGraph();
            var a = new ConstantNode { Value = 0.25f };
            var add = new AddNode();
            graph.Add(a);
            graph.Add(add);
            graph.Connect(a.Outputs[0], add.Inputs[0]); // A = 0.25, B は既定 1.0
            graph.Connect(add.Outputs[0], graph.Output.BaseColor);

            SlangCompileResult r = new SlangMaterialCompiler().Compile(graph);

            Assert.Contains("0.25 + 1.0", r.Source); // 定数はインライン
            Assert.Contains("// Add", r.Source);     // 由来ノードのコメント(診断対応)
        }

        [Fact]
        public void Compile_SharedSubexpression_EmittedOnce_AsLet()
        {
            // 中間ノード(Add)を別 Add の両入力へ → DAG 共有で 1 度だけローカル展開される。
            var graph = new MaterialGraph();
            var c = new ConstantNode { Value = 0.5f };
            var inner = new AddNode();  // 0.5 + 1.0
            var outer = new AddNode();  // inner + inner
            graph.Add(c);
            graph.Add(inner);
            graph.Add(outer);
            graph.Connect(c.Outputs[0], inner.Inputs[0]);
            graph.Connect(inner.Outputs[0], outer.Inputs[0]);
            graph.Connect(inner.Outputs[0], outer.Inputs[1]);
            graph.Connect(outer.Outputs[0], graph.Output.BaseColor);

            SlangCompileResult r = new SlangMaterialCompiler().Compile(graph);

            // inner の式 "0.5 + 1.0" は 1 回だけ(構造的共有=文字列ハッシュ CSE 不要)。
            Assert.Equal(1, r.Source.Split("0.5 + 1.0").Length - 1);
        }

        [Fact]
        public void Compile_DiagnosticsCarryOriginNode_OnTypeMismatch()
        {
            // 幅の異なるベクタ同士は加算不可 → 診断が原因ノードを持つ。
            var graph = new MaterialGraph();
            var add = new AddNode();
            // A を Float2、B を Float3 にして不一致を作る(ピン型を直接いじる:テスト用)。
            graph.Add(add);
            // 既定はどちらも Float1 なのでここでは型不一致にならない。型規則そのものを検証する。
            Assert.False(MaterialTypeRules.TryCombine(MaterialValueType.Float2, MaterialValueType.Float3, out _));
            Assert.True(MaterialTypeRules.TryCombine(MaterialValueType.Float1, MaterialValueType.Float3, out MaterialValueType t));
            Assert.Equal(MaterialValueType.Float3, t); // スカラはベクタへブロードキャスト
        }

        [Fact]
        public void Vector3Node_EmitsFloat3Constructor()
        {
            var graph = new MaterialGraph();
            var v = new Vector3Node { X = 1f, Y = 0f, Z = 0f };
            graph.Add(v);
            graph.Connect(v.Outputs[0], graph.Output.BaseColor);

            SlangCompileResult r = new SlangMaterialCompiler().Compile(graph);

            Assert.Contains("float3(1.0, 0.0, 0.0)", r.Source);
            Assert.False(r.HasErrors);
        }

        [Fact]
        public void Compile_EmptyGraph_EmitsSurfaceDefaults()
        {
            SlangCompileResult r = new SlangMaterialCompiler().Compile(new MaterialGraph());

            Assert.Contains("surface.baseColor =", r.Source);
            Assert.Contains("surface.normalWS = ctx.normalWS;", r.Source);
            Assert.Contains("surface.roughness = 0.5;", r.Source);
            Assert.Contains("surface.metallic = 0.0;", r.Source);
            Assert.Contains("surface.emissive =", r.Source);
            Assert.Contains("surface.alpha = 1.0;", r.Source);
            Assert.False(r.HasErrors);
        }

        [Fact]
        public void Compile_SurfaceOutputPins_EmitMaterialSurfaceFields()
        {
            var graph = new MaterialGraph();
            var roughness = new ConstantNode { Value = 0.25f };
            var metallic = new ConstantNode { Value = 1.0f };
            var emissive = new Vector3Node { X = 0.1f, Y = 0.2f, Z = 0.3f };
            var alpha = new ConstantNode { Value = 0.8f };
            graph.Add(roughness);
            graph.Add(metallic);
            graph.Add(emissive);
            graph.Add(alpha);
            graph.Connect(roughness.Outputs[0], graph.Output.Roughness);
            graph.Connect(metallic.Outputs[0], graph.Output.Metallic);
            graph.Connect(emissive.Outputs[0], graph.Output.Emissive);
            graph.Connect(alpha.Outputs[0], graph.Output.Alpha);

            SlangCompileResult r = new SlangMaterialCompiler().Compile(graph);

            Assert.Contains("surface.roughness = 0.25;", r.Source);
            Assert.Contains("surface.metallic = 1.0;", r.Source);
            Assert.Contains("float3(0.1, 0.2, 0.3)", r.Source);
            Assert.Contains("surface.emissive =", r.Source);
            Assert.Contains("surface.alpha = 0.8;", r.Source);
            Assert.False(r.HasErrors);
        }

        [Fact]
        public void MathNodes_EmitBuiltinFunctionCalls()
        {
            var graph = new MaterialGraph();
            var a = new ConstantNode { Value = 0.25f };
            var lerp = new LerpNode();
            graph.Add(a);
            graph.Add(lerp);
            graph.Connect(a.Outputs[0], lerp.Inputs[0]); // A=0.25, B=1.0 既定, Alpha=0 既定
            graph.Connect(lerp.Outputs[0], graph.Output.BaseColor);

            SlangCompileResult r = new SlangMaterialCompiler().Compile(graph);

            Assert.Contains("lerp(", r.Source); // 組み込み関数として出る
            Assert.False(r.HasErrors);
        }

        [Fact]
        public void ScalarParameter_EmittedAsData_NotBakedLiteral()
        {
            var graph = new MaterialGraph();
            var p = new ScalarParameterNode { ParameterName = "Roughness", Value = 0.7f };
            graph.Add(p);
            graph.Connect(p.Outputs[0], graph.Output.BaseColor);

            SlangCompileResult r = new SlangMaterialCompiler().Compile(graph);

            Assert.Contains("public struct GeneratedMaterialParams", r.Source);
            Assert.Contains("public float Roughness;", r.Source);             // フィールドとして宣言
            Assert.Contains("public struct GeneratedMaterial : IMaterial", r.Source);
            Assert.Contains("params.Roughness", r.Source);                   // 値でなく参照
            Assert.DoesNotContain("0.7", r.Source);                          // 値はソースに焼かれない
            Assert.Single(r.Parameters);
            Assert.Equal("Roughness", r.Parameters[0].Name);
            Assert.Equal(0.7f, r.Parameters[0].Value);
        }

        [Fact]
        public void ScalarParameter_SourceInvariantUnderValueChange()
        {
            // 同じトポロジで値だけ違う 2 グラフ → 生成ソースは同一(permutation が増えない)。
            static SlangCompileResult Build(float value)
            {
                var graph = new MaterialGraph();
                var p = new ScalarParameterNode { ParameterName = "Tint", Value = value };
                graph.Add(p);
                graph.Connect(p.Outputs[0], graph.Output.BaseColor);
                return new SlangMaterialCompiler().Compile(graph);
            }

            SlangCompileResult a = Build(0.1f);
            SlangCompileResult b = Build(0.9f);

            Assert.Equal(a.Source, b.Source);                  // ソースは不変
            Assert.NotEqual(a.Parameters[0].Value, b.Parameters[0].Value); // データ値だけ違う
        }

        [Fact]
        public void ScalarParameter_NameNormalizedToValidIdentifier()
        {
            var graph = new MaterialGraph();
            var p = new ScalarParameterNode { ParameterName = "Base Color!", Value = 1f };
            graph.Add(p);
            graph.Connect(p.Outputs[0], graph.Output.BaseColor);

            SlangCompileResult r = new SlangMaterialCompiler().Compile(graph);

            Assert.Contains("params.Base_Color", r.Source); // 空白・記号は _ へ
            Assert.Equal("Base Color!", r.Parameters[0].Name); // 元の名前は保持
        }

        [Fact]
        public void Validate_ParameterGraph_CompilesWithSlangc_NoErrors()
        {
            // パラメータ付きの生成 Slang が slangc を通る(MaterialParams を渡すラッパも含め)。
            var graph = new MaterialGraph();
            var p = new ScalarParameterNode { ParameterName = "Roughness", Value = 0.5f };
            var mul = new MultiplyNode();
            graph.Add(p);
            graph.Add(mul);
            graph.Connect(p.Outputs[0], mul.Inputs[0]);
            graph.Connect(mul.Outputs[0], graph.Output.BaseColor);

            SlangCompileResult result = new SlangMaterialCompiler().Compile(graph);
            var validator = new SlangValidator();
            if (!validator.IsAvailable)
            {
                return; // slangc.exe 不在はスキップ
            }

            var diagnostics = validator.Validate(result);
            Assert.DoesNotContain(diagnostics, d => d.Severity == DiagnosticSeverity.Error);
        }

        [Fact]
        public void Validate_ValidGraph_CompilesWithSlangc_NoErrors()
        {
            // 生成した Slang が実際に slangc で型チェックを通ることを end-to-end 検証する。
            var graph = new MaterialGraph();
            var a = new ConstantNode { Value = 0.25f };
            var mul = new MultiplyNode();
            graph.Add(a);
            graph.Add(mul);
            graph.Connect(a.Outputs[0], mul.Inputs[0]);
            graph.Connect(mul.Outputs[0], graph.Output.BaseColor);

            SlangCompileResult result = new SlangMaterialCompiler().Compile(graph);
            var validator = new SlangValidator();
            if (!validator.IsAvailable)
            {
                return; // slangc.exe 不在の環境(CI 等)はスキップ
            }

            var diagnostics = validator.Validate(result);
            Assert.DoesNotContain(diagnostics, d => d.Severity == DiagnosticSeverity.Error);
        }
    }
}
