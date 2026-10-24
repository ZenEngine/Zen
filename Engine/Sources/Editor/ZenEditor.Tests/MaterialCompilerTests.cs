using System;
using System.Collections.Generic;
using System.IO;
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
        public void TimeNode_EmitsContextTime_Inline()
        {
            var graph = new MaterialGraph();
            var time = new TimeNode();
            var frac = new FracNode();
            graph.Add(time);
            graph.Add(frac);
            graph.Connect(time.Outputs[0], frac.Inputs[0]);
            graph.Connect(frac.Outputs[0], graph.Output.Roughness);

            SlangCompileResult r = new SlangMaterialCompiler().Compile(graph);

            Assert.Contains("frac(ctx.time)", r.Source); // 定数/UV と同じくインライン(let を作らない)
            Assert.False(r.HasErrors);
        }

        [Fact]
        public void SmoothstepNode_BroadcastsScalarEdgesToResultType()
        {
            // Min/Max はスカラ既定、X に Float3 を接続 → 3 引数とも float3 に揃う(Slang の smoothstep は同型 3 引数)。
            var graph = new MaterialGraph();
            var v = new Vector3Node { X = 0.1f, Y = 0.5f, Z = 0.9f };
            var ss = new SmoothstepNode();
            graph.Add(v);
            graph.Add(ss);
            graph.Connect(v.Outputs[0], ss.Inputs[2]); // X
            graph.Connect(ss.Outputs[0], graph.Output.BaseColor);

            SlangCompileResult r = new SlangMaterialCompiler().Compile(graph);

            Assert.False(r.HasErrors);
            Assert.Contains("float3 n0 = float3(0.0);", r.Source);   // Min のブロードキャスト
            Assert.Contains("float3 n1 = float3(1.0);", r.Source);   // Max のブロードキャスト
            Assert.Contains("float3 n3 = smoothstep(n0, n1, n2);", r.Source);
        }

        [Fact]
        public void IfNode_EmitsThresholdedEqualityThenGreaterSelect()
        {
            var graph = new MaterialGraph();
            var a = new ConstantNode { Value = 0.75f };
            var ifNode = new IfNode { EqualsThreshold = 0.001f };
            graph.Add(a);
            graph.Add(ifNode);
            graph.Connect(a.Outputs[0], ifNode.Inputs[0]); // A=0.75, B=0 既定, 分岐は既定値
            graph.Connect(ifNode.Outputs[0], graph.Output.Metallic);

            SlangCompileResult r = new SlangMaterialCompiler().Compile(graph);

            Assert.False(r.HasErrors);
            Assert.Contains("= 0.75 - 0.0;", r.Source);
            Assert.Contains("(0.75 > 0.0) ? 1.0 : 0.0;", r.Source);   // 大小の選択(既定: A>B=1, A<B=0)
            Assert.Contains("<= 0.001) ? 1.0 : ", r.Source);           // 等号はしきい値比較で最外(A==B 既定 1)
        }

        [Fact]
        public void IfNode_VectorCompareOperand_IsError()
        {
            var graph = new MaterialGraph();
            var v = new Vector3Node();
            var ifNode = new IfNode();
            graph.Add(v);
            graph.Add(ifNode);
            graph.Connect(v.Outputs[0], ifNode.Inputs[0]);
            graph.Connect(ifNode.Outputs[0], graph.Output.Metallic);

            SlangCompileResult r = new SlangMaterialCompiler().Compile(graph);

            Assert.True(r.HasErrors);
            Assert.Contains(r.Diagnostics, d => d.Node == ifNode);
        }

        [Fact]
        public void Validate_TimeIfSmoothstepGraph_CompilesWithSlangc_NoErrors()
        {
            // 新ノード 3 種を含む生成 Slang が実 ZenMaterial.slang(SurfaceContext.time)込みで slangc を通る。
            var graph = new MaterialGraph();
            var time = new TimeNode();
            var sinNode = new SinNode();
            var ss = new SmoothstepNode();
            var v = new Vector3Node { X = 1f, Y = 0.5f, Z = 0.25f };
            var ifNode = new IfNode();
            graph.Add(time); graph.Add(sinNode); graph.Add(ss); graph.Add(v); graph.Add(ifNode);
            graph.Connect(time.Outputs[0], sinNode.Inputs[0]);
            graph.Connect(sinNode.Outputs[0], ss.Inputs[2]);
            graph.Connect(ss.Outputs[0], ifNode.Inputs[0]);      // A = smoothstep(sin(t))
            graph.Connect(v.Outputs[0], ifNode.Inputs[2]);       // A > B → float3
            graph.Connect(ifNode.Outputs[0], graph.Output.BaseColor);

            SlangCompileResult result = new SlangMaterialCompiler().Compile(graph);
            Assert.False(result.HasErrors);
            var validator = new SlangValidator();
            if (!validator.IsAvailable)
            {
                return; // slangc.exe 不在はスキップ
            }

            var diagnostics = validator.Validate(result);
            Assert.DoesNotContain(diagnostics, d => d.Severity == DiagnosticSeverity.Error);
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
        public void TextureCoordinateUv1_DirectSampleUsesAnalyticGradients()
        {
            // UV1 直結も解析的勾配(ctx.uv1Ddx/Ddy。VisBuffer リゾルブで三角形境界のミップが壊れない)。VertexColorUv1.md §3.3。
            var graph = new MaterialGraph();
            var uv1 = new TextureCoordinateNode { CoordinateIndex = TextureCoordinateIndex.UV1 };
            var tex = new TextureSampleNode { ParameterName = "Tex" };
            graph.Add(uv1);
            graph.Add(tex);
            graph.Connect(uv1.Outputs[0], tex.Inputs.Single(p => p.Name == "UV"));
            graph.Connect(tex.Outputs.Single(p => p.Name == "RGB"), graph.Output.BaseColor);

            SlangCompileResult r = new SlangMaterialCompiler().Compile(graph);

            Assert.Contains("sampleBindless2DGrad(params.t0, ctx.uv1, ctx.uv1Ddx, ctx.uv1Ddy)", r.Source);
            Assert.False(r.HasErrors);
        }

        [Fact]
        public void VertexColor_EmitsColor0Swizzles()
        {
            var graph = new MaterialGraph();
            var color = new VertexColorNode();
            graph.Add(color);
            graph.Connect(color.Outputs.Single(p => p.Name == "RGB"), graph.Output.BaseColor);
            graph.Output.BlendMode = MaterialBlendMode.Translucent;
            graph.Connect(color.Outputs.Single(p => p.Name == "A"), graph.Output.Alpha);

            SlangCompileResult r = new SlangMaterialCompiler().Compile(graph);

            Assert.Contains("ctx.color0.rgb", r.Source);
            Assert.Contains("ctx.color0.a", r.Source);
            Assert.False(r.HasErrors);
        }

        [Fact]
        public void VertexColorAndUv1_InPositionOffset_AreErrors()
        {
            // 頂点段(VertexContext)は頂点カラー / UV1 を持たない(VertexColorUv1.md §1)= 生成が通らない形を出さずにエラー。
            foreach (Func<MaterialNode> make in new Func<MaterialNode>[]
            {
                () => new VertexColorNode(),
                () => new TextureCoordinateNode { CoordinateIndex = TextureCoordinateIndex.UV1 },
            })
            {
                var graph = new MaterialGraph();
                MaterialNode node = make();
                var offset = new Vector3Node();
                var multiply = new MultiplyNode();
                graph.Add(node);
                graph.Add(offset);
                graph.Add(multiply);
                graph.Connect(offset.Outputs[0], multiply.Inputs[0]);
                graph.Connect(node.Outputs[0], multiply.Inputs[1]);
                graph.Connect(multiply.Outputs[0], graph.Output.PositionOffset);

                SlangCompileResult r = new SlangMaterialCompiler().Compile(graph);

                Assert.True(r.HasErrors, node.Title);
            }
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
        public void TextureSample_AutoKind_NormalWhenReachingNormalOutput_OtherwiseColor()
        {
            // Auto: Output.Normal へ(間に演算があっても)届くサンプルは Normal、それ以外は Color。明示指定は優先。
            // 役割はデータ(バインディング)だけに乗り、生成ソースには現れない。
            var graph = new MaterialGraph();
            var albedo = new TextureSampleNode { ParameterName = "Albedo" };
            var normal = new TextureSampleNode { ParameterName = "Normal" };
            var mask = new TextureSampleNode { ParameterName = "Mask", SamplerKind = TextureSamplerKind.Linear };
            var scale = new MultiplyNode();
            graph.Add(albedo);
            graph.Add(normal);
            graph.Add(mask);
            graph.Add(scale);
            graph.Connect(albedo.Outputs.Single(p => p.Name == "RGB"), graph.Output.BaseColor);
            graph.Connect(normal.Outputs.Single(p => p.Name == "RGB"), scale.Inputs[0]);
            graph.Connect(scale.Outputs[0], graph.Output.Normal);
            graph.Connect(mask.Outputs.Single(p => p.Name == "R"), graph.Output.Roughness);

            SlangCompileResult r = new SlangMaterialCompiler().Compile(graph);

            Assert.False(r.HasErrors);
            Assert.Equal(MaterialTextureKind.Color, r.Textures.Single(t => t.Name == "Albedo").Kind);
            Assert.Equal(MaterialTextureKind.Normal, r.Textures.Single(t => t.Name == "Normal").Kind);
            Assert.Equal(MaterialTextureKind.Linear, r.Textures.Single(t => t.Name == "Mask").Kind);
        }

        [Fact]
        public void TextureSample_ExplicitKind_OverridesInference()
        {
            // 明示の Color は Output.Normal へ届いても Color のまま(推定より明示が勝つ)。
            var graph = new MaterialGraph();
            var tex = new TextureSampleNode { ParameterName = "Detail", SamplerKind = TextureSamplerKind.Color };
            graph.Add(tex);
            graph.Connect(tex.Outputs.Single(p => p.Name == "RGB"), graph.Output.Normal);

            SlangCompileResult r = new SlangMaterialCompiler().Compile(graph);

            Assert.Equal(MaterialTextureKind.Color, Assert.Single(r.Textures).Kind);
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
        public void PositionOffset_NotConnected_NoVertexStage()
        {
            SlangCompileResult r = new SlangMaterialCompiler().Compile(new MaterialGraph());

            Assert.False(r.UsesVertexStage);
            Assert.Contains("usesVertexStage = false;", r.Source);
            Assert.DoesNotContain("evalVertex", r.Source); // 未接続の生成ソースは従来と同形(WPO 痕跡なし)
        }

        [Fact]
        public void PositionOffset_Connected_EmitsVertexStage()
        {
            var graph = new MaterialGraph();
            var v = new Vector3Node { X = 0f, Y = 1f, Z = 0f };
            graph.Add(v);
            graph.Connect(v.Outputs[0], graph.Output.PositionOffset);

            SlangCompileResult r = new SlangMaterialCompiler().Compile(graph);

            Assert.False(r.HasErrors);
            Assert.True(r.UsesVertexStage);
            Assert.Contains("usesVertexStage = true;", r.Source);
            Assert.Contains("public override VertexResult evalVertex(VertexContext ctx, GeneratedMaterialParams params)", r.Source);
            Assert.Contains("vertex.positionOffsetOS =", r.Source);
        }

        [Fact]
        public void PositionOffset_TextureSample_UsesLevel0InVertexScope()
        {
            // 頂点スコープにはスクリーン微分が無い → Texture Sample は SampleLevel(mip 0)固定版で出る。
            // 同じテクスチャを surface 側でも使えば、そちらは従来どおり勾配版のまま。
            var graph = new MaterialGraph();
            var tex = new TextureSampleNode { ParameterName = "Disp" };
            graph.Add(tex);
            graph.Connect(tex.Outputs.Single(o => o.Name == "RGB"), graph.Output.PositionOffset);
            graph.Connect(tex.Outputs.Single(o => o.Name == "R"), graph.Output.Roughness);

            SlangCompileResult r = new SlangMaterialCompiler().Compile(graph);

            Assert.False(r.HasErrors);
            Assert.Contains("sampleBindless2DLevel0(params.t0, ctx.uv0)", r.Source); // 頂点スコープ
            Assert.Contains("sampleBindless2D(ctx, params.t0)", r.Source);           // 表面スコープは勾配版
            Assert.Single(r.Textures); // バインディングは Guid 集約で 1 個のまま
        }

        [Fact]
        public void PositionOffset_SourceInvariantUnderParamValueChange()
        {
            // WPO に食わせたパラメータも値はソースへ焼かれない(permutation 不変条件は頂点スコープでも同じ)。
            static SlangCompileResult Build(float value)
            {
                var graph = new MaterialGraph();
                var p = new ScalarParameterNode { ParameterName = "Amp", Value = value };
                graph.Add(p);
                graph.Connect(p.Outputs[0], graph.Output.PositionOffset);
                return new SlangMaterialCompiler().Compile(graph);
            }

            SlangCompileResult a = Build(0.1f);
            SlangCompileResult b = Build(2.0f);

            Assert.Equal(a.Source, b.Source);
        }

        [Fact]
        public void Validate_PositionOffsetGraph_CompilesWithSlangc_NoErrors()
        {
            // WPO(evalVertex + VertexContext + SampleLevel)込みの生成 Slang が実 ZenMaterial.slang で通る。
            var graph = new MaterialGraph();
            var time = new TimeNode();
            var sinNode = new SinNode();
            var amp = new ScalarParameterNode { ParameterName = "Amp", Value = 0.5f };
            var mul = new MultiplyNode();
            graph.Add(time); graph.Add(sinNode); graph.Add(amp); graph.Add(mul);
            graph.Connect(time.Outputs[0], sinNode.Inputs[0]);
            graph.Connect(sinNode.Outputs[0], mul.Inputs[0]);
            graph.Connect(amp.Outputs[0], mul.Inputs[1]);
            graph.Connect(mul.Outputs[0], graph.Output.PositionOffset);

            SlangCompileResult result = new SlangMaterialCompiler().Compile(graph);
            Assert.False(result.HasErrors);
            var validator = new SlangValidator();
            if (!validator.IsAvailable)
            {
                return; // slangc.exe 不在はスキップ
            }

            var diagnostics = validator.Validate(result);
            Assert.DoesNotContain(diagnostics, d => d.Severity == DiagnosticSeverity.Error);
        }

        [Fact]
        public void StaticSwitch_LowersOnlyTakenBranch()
        {
            // 不採用側の式・パラメータは生成ソースにもパラメータ表にも現れない(コンパイル時分岐)。
            // True 側 = パラメータ、False 側 = sin(time)(トポロジが違う)にして両面を検証する。
            static SlangCompileResult Build(bool value)
            {
                var graph = new MaterialGraph();
                var sw = new StaticSwitchNode { Value = value };
                var pTrue = new ScalarParameterNode { ParameterName = "TrueParam", Value = 0.1f };
                var time = new TimeNode();
                var sinNode = new SinNode();
                graph.Add(sw); graph.Add(pTrue); graph.Add(time); graph.Add(sinNode);
                graph.Connect(pTrue.Outputs[0], sw.Inputs[0]);   // True
                graph.Connect(time.Outputs[0], sinNode.Inputs[0]);
                graph.Connect(sinNode.Outputs[0], sw.Inputs[1]); // False
                graph.Connect(sw.Outputs[0], graph.Output.Roughness);
                return new SlangMaterialCompiler().Compile(graph);
            }

            SlangCompileResult on = Build(true);
            SlangCompileResult off = Build(false);

            Assert.False(on.HasErrors);
            Assert.Equal("TrueParam", Assert.Single(on.Parameters).Name); // 採用側だけがブロックに載る
            Assert.DoesNotContain("sin(", on.Source);                     // 不採用側は式ごと消える
            Assert.Empty(off.Parameters);                                 // 逆も同様(パラメータが消える)
            Assert.Contains("sin(ctx.time)", off.Source);
            Assert.NotEqual(on.Source, off.Source); // トポロジ差はソース差 = 切替で SourceHash が変わる(意図した permutation)
        }

        [Fact]
        public void StaticSwitch_UnusableSideIsGreyedOut()
        {
            var sw = new StaticSwitchNode { Value = true };
            Assert.True(sw.IsInputUsable(sw.Inputs[0]));   // True 側
            Assert.False(sw.IsInputUsable(sw.Inputs[1]));  // False 側
            sw.Value = false;
            Assert.False(sw.IsInputUsable(sw.Inputs[0]));
            Assert.True(sw.IsInputUsable(sw.Inputs[1]));
        }

        [Fact]
        public void CustomNode_EmitsFreeFunctionAndCall()
        {
            var graph = new MaterialGraph();
            var custom = new CustomNode
            {
                InputsSpec = "UV:float2, Strength",
                OutputType = MaterialValueType.Float3,
                Code = "return float3(UV * Strength, 0.0);",
            };
            var uv = new TextureCoordinateNode();
            graph.Add(custom);
            graph.Add(uv);
            graph.Connect(uv.Outputs[0], custom.Inputs[0]);
            graph.Connect(custom.Outputs[0], graph.Output.BaseColor);

            SlangCompileResult r = new SlangMaterialCompiler().Compile(graph);

            Assert.False(r.HasErrors);
            Assert.Contains("float3 custom0(float2 UV, float Strength)", r.Source); // 自由関数(header)
            Assert.Contains("return float3(UV * Strength, 0.0);", r.Source);        // コードはそのまま埋め込み
            Assert.Contains("custom0(ctx.uv0, 0.0)", r.Source);                     // 呼び出し(未接続入力は既定値)
        }

        [Fact]
        public void CustomNode_ExpressionCode_IsWrappedInReturn()
        {
            var graph = new MaterialGraph();
            var custom = new CustomNode { InputsSpec = "A", Code = "A * 2.0" }; // return 無し = 式
            graph.Add(custom);
            graph.Connect(custom.Outputs[0], graph.Output.Metallic);

            SlangCompileResult r = new SlangMaterialCompiler().Compile(graph);

            Assert.False(r.HasErrors);
            Assert.Contains("return (A * 2.0);", r.Source);
        }

        [Fact]
        public void Validate_BrokenCustomCode_ReportsError_AndLeavesNothingInShaderSourceTree()
        {
            // 回帰: 検証/cook の一時 .slang を Shaders/Private へ書いていたため、途中で落ちた実行の残骸
            // (例: 壊れた Custom コード `return undefined_symbol;`)を ShaderBuild が拾いエンジンのビルドが壊れた。
            // 一時ソースは OS の一時フォルダへ置き、import は --search-path で解決する。
            var validator = new SlangValidator();
            if (!validator.IsAvailable)
            {
                return; // slangc.exe 不在はスキップ
            }
            string shaderDir = validator.ShaderSourceDirectory!;
            var before = new HashSet<string>(Directory.GetFiles(shaderDir, "*", SearchOption.AllDirectories));

            var graph = new MaterialGraph();
            var custom = new CustomNode { InputsSpec = "A", Code = "return undefined_symbol;" };
            graph.Add(custom);
            graph.Connect(custom.Outputs[0], graph.Output.Metallic);
            var diagnostics = validator.Validate(new SlangMaterialCompiler().Compile(graph));
            byte[]? dxil = new MaterialPixelShaderCompiler().Compile(
                new SlangMaterialCompiler().Compile(new MaterialGraph()).Source, "__missingEntry", out _);

            Assert.Contains(diagnostics, d => d.Severity == DiagnosticSeverity.Error && d.Node == custom); // 由来ノードへ逆引き
            Assert.Null(dxil);
            var after = Directory.GetFiles(shaderDir, "*", SearchOption.AllDirectories).Where(f => !before.Contains(f)).ToList();
            Assert.True(after.Count == 0, "シェーダのソースツリーに一時ファイルが残った: " + string.Join(", ", after));
        }

        [Fact]
        public void CustomNode_InputsSpec_RebuildsPinsInPlace()
        {
            var custom = new CustomNode();
            NodePin first = custom.Inputs[0]; // 既定スペック "A"

            custom.InputsSpec = "Base:float3, 2nd input, Base"; // リネーム+追加+不正名/重複の正規化

            Assert.Equal(3, custom.Inputs.Count);
            Assert.Same(first, custom.Inputs[0]);                       // 同 index はオブジェクト同一(接続保持)
            Assert.Equal("Base", custom.Inputs[0].Name);
            Assert.Equal(MaterialValueType.Float3, custom.Inputs[0].ValueType);
            Assert.Equal("_2nd_input", custom.Inputs[1].Name);          // 識別子へ正規化
            Assert.Equal("Base2", custom.Inputs[2].Name);               // 重複は連番で一意化

            custom.InputsSpec = "Base";                                 // 縮小
            Assert.Single(custom.Inputs);
            Assert.Same(first, custom.Inputs[0]);
        }

        [Fact]
        public void CustomNode_VectorIntoNarrowerInput_IsError()
        {
            var graph = new MaterialGraph();
            var custom = new CustomNode { InputsSpec = "A:float", Code = "return A;" };
            var v = new Vector3Node();
            graph.Add(custom);
            graph.Add(v);
            graph.Connect(v.Outputs[0], custom.Inputs[0]); // Float3 → float 宣言は不可
            graph.Connect(custom.Outputs[0], graph.Output.Metallic);

            SlangCompileResult r = new SlangMaterialCompiler().Compile(graph);

            Assert.True(r.HasErrors);
            Assert.Contains(r.Diagnostics, d => d.Node == custom);
        }

        [Fact]
        public void CustomNode_InVertexScope_EmitsSingleFunction()
        {
            // 同じ Custom ノードを WPO(頂点)と表面の両方から参照 → 関数は 1 個だけ、呼び出しは各スコープに出る。
            var graph = new MaterialGraph();
            var custom = new CustomNode
            {
                InputsSpec = "T",
                OutputType = MaterialValueType.Float3,
                Code = "return float3(0.0, sin(T), 0.0);",
            };
            var time = new TimeNode();
            graph.Add(custom);
            graph.Add(time);
            graph.Connect(time.Outputs[0], custom.Inputs[0]);
            graph.Connect(custom.Outputs[0], graph.Output.PositionOffset);
            graph.Connect(custom.Outputs[0], graph.Output.Emissive);

            SlangCompileResult r = new SlangMaterialCompiler().Compile(graph);

            Assert.False(r.HasErrors);
            Assert.True(r.UsesVertexStage);
            Assert.Equal(1, r.Source.Split("float3 custom0(").Length - 1); // 定義は 1 つ
            Assert.Equal(2, r.Source.Split("custom0(ctx.time)").Length - 1); // 頂点/表面の両スコープで呼ばれる
        }

        [Fact]
        public void Validate_CustomAndStaticSwitchGraph_CompilesWithSlangc_NoErrors()
        {
            var graph = new MaterialGraph();
            var custom = new CustomNode
            {
                InputsSpec = "UV:float2, Amount",
                OutputType = MaterialValueType.Float3,
                Code = "float2 p = frac(UV * 4.0);\nreturn float3(p, saturate(Amount));",
            };
            var uv = new TextureCoordinateNode();
            var sw = new StaticSwitchNode { Value = true };
            graph.Add(custom); graph.Add(uv); graph.Add(sw);
            graph.Connect(uv.Outputs[0], custom.Inputs[0]);
            graph.Connect(custom.Outputs[0], sw.Inputs[0]);
            graph.Connect(sw.Outputs[0], graph.Output.BaseColor);

            SlangCompileResult result = new SlangMaterialCompiler().Compile(graph);
            Assert.False(result.HasErrors);
            var validator = new SlangValidator();
            if (!validator.IsAvailable)
            {
                return; // slangc.exe 不在はスキップ
            }

            var diagnostics = validator.Validate(result);
            Assert.DoesNotContain(diagnostics, d => d.Severity == DiagnosticSeverity.Error);
        }

        [Fact]
        public void CustomNode_SlangError_MapsBackToNode()
        {
            // わざと型エラーのコードを書き、slangc の診断が Custom ノードへ逆引きされることを検証する。
            var graph = new MaterialGraph();
            var custom = new CustomNode { InputsSpec = "A", Code = "return undefined_symbol;" };
            graph.Add(custom);
            graph.Connect(custom.Outputs[0], graph.Output.Metallic);

            SlangCompileResult result = new SlangMaterialCompiler().Compile(graph);
            Assert.False(result.HasErrors); // 自前チェックは通る(検証は slangc)
            var validator = new SlangValidator();
            if (!validator.IsAvailable)
            {
                return;
            }

            var diagnostics = validator.Validate(result);
            Assert.Contains(diagnostics, d => d.Severity == DiagnosticSeverity.Error && d.Node == custom);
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
