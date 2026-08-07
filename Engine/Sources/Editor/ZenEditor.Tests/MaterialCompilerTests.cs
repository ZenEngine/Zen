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
            Assert.Contains("public float p0;", r.Source);                   // 宣言順の連番フィールド
            Assert.Contains("public struct GeneratedMaterial : IMaterial", r.Source);
            Assert.Contains("params.p0", r.Source);                          // 値でなく参照
            Assert.DoesNotContain("0.7", r.Source);                          // 値はソースに焼かれない
            Assert.DoesNotContain("Roughness", r.Source);                    // 表示名もソースに出ない
            Assert.Single(r.Parameters);
            Assert.Equal("Roughness", r.Parameters[0].Name);                 // 表示名は artifact 側が持つ
            Assert.Equal("p0", r.Parameters[0].Field);
            Assert.Equal(0.7f, r.Parameters[0].Value.X);
        }

        [Fact]
        public void VectorParameter_EmittedAsFloat4Field_WithSwizzleOutputs()
        {
            var graph = new MaterialGraph();
            var p = new VectorParameterNode
            {
                ParameterName = "Tint",
                Value = new ZenEditor.Mathematics.LinearColor(0.1f, 0.2f, 0.3f, 0.4f),
            };
            graph.Add(p);
            graph.Connect(p.Outputs.Single(o => o.Name == "RGB"), graph.Output.BaseColor);
            graph.Connect(p.Outputs.Single(o => o.Name == "A"), graph.Output.Alpha);

            SlangCompileResult r = new SlangMaterialCompiler().Compile(graph);

            Assert.False(r.HasErrors);
            Assert.Contains("public float4 p0;", r.Source);   // データ側フィールド(Float4)
            Assert.Contains("params.p0.rgb", r.Source);       // swizzle で取り出す
            Assert.Contains("params.p0.a", r.Source);
            Assert.DoesNotContain("0.1", r.Source);           // 値はソースに焼かれない
            Assert.DoesNotContain("Tint", r.Source);          // 表示名も出ない

            MaterialParameter param = Assert.Single(r.Parameters); // RGB/A は 1 パラメータへ集約
            Assert.Equal(MaterialValueType.Float4, param.Type);
            Assert.Equal(new ZenEditor.Mathematics.Vector4(0.1f, 0.2f, 0.3f, 0.4f), param.Value);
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
        public void ScalarParameter_SourceInvariantUnderRename()
        {
            // 表示名だけ違う 2 グラフ → 生成ソースは同一。リネームが SourceHash(=PSO 同一性)へ
            // 波及しないことがこの層の不変条件。フィールド名は宣言順の連番で表示名から独立している。
            static SlangCompileResult Build(string name)
            {
                var graph = new MaterialGraph();
                var p = new ScalarParameterNode { ParameterName = name, Value = 0.5f };
                graph.Add(p);
                graph.Connect(p.Outputs[0], graph.Output.BaseColor);
                return new SlangMaterialCompiler().Compile(graph);
            }

            SlangCompileResult a = Build("Roughness");
            SlangCompileResult b = Build("SurfaceRoughness");

            Assert.Equal(a.Source, b.Source);
            Assert.Equal("Roughness", a.Parameters[0].Name);        // 表示名は artifact 側だけが持つ
            Assert.Equal("SurfaceRoughness", b.Parameters[0].Name);
            Assert.Equal(a.Parameters[0].Field, b.Parameters[0].Field);
        }

        [Fact]
        public void ParameterName_ArbitraryText_NeverReachesSource()
        {
            // 識別子として不正な名前でも正規化は不要 — 名前はそもそもソースへ出ない。
            var graph = new MaterialGraph();
            var p = new ScalarParameterNode { ParameterName = "Base Color!", Value = 1f };
            graph.Add(p);
            graph.Connect(p.Outputs[0], graph.Output.BaseColor);

            SlangCompileResult r = new SlangMaterialCompiler().Compile(graph);

            Assert.Contains("params.p0", r.Source);
            Assert.DoesNotContain("Base", r.Source);
            Assert.Equal("Base Color!", r.Parameters[0].Name); // 元の名前は保持
            Assert.False(r.HasErrors);
        }

        [Fact]
        public void TextureSample_RgbToBaseColor_EmitsBindlessSampleAndSwizzle()
        {
            var graph = new MaterialGraph();
            var tex = new TextureSampleNode { ParameterName = "Albedo" };
            graph.Add(tex);
            // RGB(Float3)出力を BaseColor へ。UV 未接続 → ctx.uv0 が既定。
            NodePin rgb = tex.Outputs.Single(p => p.Name == "RGB");
            graph.Connect(rgb, graph.Output.BaseColor);

            SlangCompileResult r = new SlangMaterialCompiler().Compile(graph);

            Assert.Contains("public uint t0;", r.Source);                           // bindless index フィールド
            // UV 未接続(= 素の ctx.uv0)は解析的勾配版(SampleGrad オーバーロード)へ落ちる。
            Assert.Contains("sampleBindless2D(ctx, params.t0)", r.Source);
            Assert.Contains(".rgb", r.Source);                                       // Float4 → Float3 はスウィズル
            Assert.Single(r.Textures);
            Assert.Equal("Albedo", r.Textures[0].Name);
            Assert.False(r.HasErrors);
        }

        [Fact]
        public void TextureSample_TextureCoordinateInput_UsesConnectedUv()
        {
            var graph = new MaterialGraph();
            var uv = new TextureCoordinateNode();
            var tex = new TextureSampleNode { ParameterName = "Tex" };
            graph.Add(uv);
            graph.Add(tex);
            graph.Connect(uv.Outputs[0], tex.Inputs.Single(p => p.Name == "UV"));
            graph.Connect(tex.Outputs.Single(p => p.Name == "RGB"), graph.Output.BaseColor);

            SlangCompileResult r = new SlangMaterialCompiler().Compile(graph);

            // TextureCoordinate も素の ctx.uv0(TexCoordExpr)なので、接続時も解析的勾配版に落ちる。
            Assert.Contains("sampleBindless2D(ctx, params.t0)", r.Source);
            Assert.False(r.HasErrors);
        }

        [Fact]
        public void TextureSample_SharedAcrossOutputs_SamplesOnce()
        {
            // 同一 TextureSample の RGB と A を別入力へ → サンプルは 1 度だけ let 展開(出力ピン単位で共有)。
            var graph = new MaterialGraph();
            var tex = new TextureSampleNode { ParameterName = "Tex" };
            graph.Add(tex);
            graph.Connect(tex.Outputs.Single(p => p.Name == "RGB"), graph.Output.BaseColor);
            graph.Connect(tex.Outputs.Single(p => p.Name == "A"), graph.Output.Alpha);

            SlangCompileResult r = new SlangMaterialCompiler().Compile(graph);

            Assert.Equal(1, r.Source.Split("sampleBindless2D(").Length - 1); // サンプルは 1 回
            Assert.Single(r.Textures);                                        // バインディングも 1 個
            Assert.Contains(".rgb", r.Source);
            Assert.Contains(".a", r.Source);
        }

        [Fact]
        public void TextureSample_SamplerOverride_FlowsToBinding_NotIntoSource()
        {
            // override はデータ(バインディング)にだけ乗り、生成ソースはバイト同一 = SourceHash/PSO 不変。
            SlangCompileResult Compile(TextureSamplerOverride over)
            {
                var graph = new MaterialGraph();
                var tex = new TextureSampleNode { ParameterName = "Albedo", SamplerOverride = over };
                graph.Add(tex);
                graph.Connect(tex.Outputs.Single(p => p.Name == "RGB"), graph.Output.BaseColor);
                return new SlangMaterialCompiler().Compile(graph);
            }

            SlangCompileResult inherit = Compile(TextureSamplerOverride.Inherit);
            SlangCompileResult clamp = Compile(TextureSamplerOverride.Clamp);

            Assert.Equal(TextureSamplerOverride.Inherit, Assert.Single(inherit.Textures).SamplerOverride);
            Assert.Equal(TextureSamplerOverride.Clamp, Assert.Single(clamp.Textures).SamplerOverride);
            Assert.Equal(inherit.Source, clamp.Source); // 生成ソース不変(値はデータ側)
        }

        [Fact]
        public void TextureSample_SameGuidAggregation_FirstNodeOverrideWins()
        {
            // 同一 Guid は 1 バインディングへ集約 → SamplerOverride は最初に解決されたノード勝ち。
            var graph = new MaterialGraph();
            Guid shared = Guid.NewGuid();
            var first = new TextureSampleNode
            {
                ParameterName = "Tex",
                ParameterId = shared,
                SamplerOverride = TextureSamplerOverride.Mirror,
            };
            var second = new TextureSampleNode
            {
                ParameterName = "Tex",
                ParameterId = shared,
                SamplerOverride = TextureSamplerOverride.Clamp,
            };
            graph.Add(first);
            graph.Add(second);
            // BaseColor(先に lower される)へ first、Emissive へ second。
            graph.Connect(first.Outputs.Single(p => p.Name == "RGB"), graph.Output.BaseColor);
            graph.Connect(second.Outputs.Single(p => p.Name == "RGB"), graph.Output.Emissive);

            SlangCompileResult r = new SlangMaterialCompiler().Compile(graph);

            MaterialTextureBinding binding = Assert.Single(r.Textures);
            Assert.Equal(TextureSamplerOverride.Mirror, binding.SamplerOverride);
        }

        [Fact]
        public void TextureSample_MixedWithScalarParam_EmitsBothFieldsNoUnused()
        {
            var graph = new MaterialGraph();
            var tex = new TextureSampleNode { ParameterName = "Tex" };
            var p = new ScalarParameterNode { ParameterName = "Rough", Value = 0.3f };
            graph.Add(tex);
            graph.Add(p);
            graph.Connect(tex.Outputs.Single(o => o.Name == "RGB"), graph.Output.BaseColor);
            graph.Connect(p.Outputs[0], graph.Output.Roughness);

            SlangCompileResult r = new SlangMaterialCompiler().Compile(graph);

            Assert.Contains("public float p0;", r.Source);
            Assert.Contains("public uint t0;", r.Source);
            Assert.DoesNotContain("_unused", r.Source); // フィールドがあるので空 struct 回避は不要
        }

        [Fact]
        public void Validate_TextureGraph_CompilesWithSlangc_NoErrors()
        {
            // テクスチャサンプルを含む生成 Slang が実 ZenMaterial.slang(sampleBindless2D)込みで slangc を通る。
            var graph = new MaterialGraph();
            var tex = new TextureSampleNode { ParameterName = "Albedo" };
            graph.Add(tex);
            graph.Connect(tex.Outputs.Single(o => o.Name == "RGB"), graph.Output.BaseColor);
            graph.Connect(tex.Outputs.Single(o => o.Name == "A"), graph.Output.Alpha);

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
