using System.Collections.Generic;
using System.Linq;
using Xunit;
using ZenEditor.Material.Compiler;
using ZenEditor.Material.Model;
using ZenEditor.Material.Model.Nodes;

namespace ZenEditor.Tests
{
    /// <summary>
    /// Object Position / Transform Position / Transform Vector(Docs/Design/MaterialObjectContext.md O1)。
    /// 生成コードの形、表面と頂点段で使えること、Opacity Mask では拒否すること、焼きの近似の印(Object)。
    /// </summary>
    public sealed class MaterialObjectNodeTests
    {
        private static SlangCompileResult Compile(MaterialGraph graph) => new SlangMaterialCompiler().Compile(graph);

        private static string Errors(SlangCompileResult r) => string.Join("; ", r.Diagnostics.Select(d => d.Message));

        [Fact]
        public void SurfaceUseEmitsTheTransformsAndIsRecorded()
        {
            // 室内表現の形: オブジェクト空間の位置(World Position をワールド → オブジェクト)+ 原点 + 方向の変換
            var graph = new MaterialGraph();
            var world = new WorldPositionNode();
            var toObject = new TransformPositionNode();
            var origin = new ObjectPositionNode();
            var toWorld = new TransformVectorNode { Direction = ObjectTransformDirection.ObjectToWorld };
            var add = new AddNode();
            var frac = new FracNode();
            foreach (MaterialNode n in new MaterialNode[] { world, toObject, origin, toWorld, add, frac })
            {
                graph.Add(n);
            }
            graph.Connect(world.Outputs[0], toObject.Inputs[0]);
            graph.Connect(origin.Outputs[0], toWorld.Inputs[0]);
            graph.Connect(toObject.Outputs[0], add.Inputs[0]);
            graph.Connect(toWorld.Outputs[0], add.Inputs[1]);
            graph.Connect(add.Outputs[0], frac.Inputs[0]);
            graph.Connect(frac.Outputs[0], graph.Output.BaseColor);

            SlangCompileResult r = Compile(graph);

            Assert.False(r.HasErrors, Errors(r));
            Assert.Contains("WorldToObjectPosition(ctx.localToWorld, ctx.positionWS)", r.Source);
            Assert.Contains("ObjectToWorldVector(ctx.localToWorld, ObjectPositionFromLocalToWorld(ctx.localToWorld))", r.Source);
            Assert.True(r.ContextReads.HasFlag(SurfaceContextReads.Object));
            Assert.Equal("Transform Vector (Object → World)", toWorld.Title);
        }

        [Fact]
        public void ScalarInputIsBroadcastAndOtherWidthsAreRejected()
        {
            var graph = new MaterialGraph();
            var constant = new ConstantNode { Value = 2f };
            var transform = new TransformVectorNode();
            graph.Add(constant);
            graph.Add(transform);
            graph.Connect(constant.Outputs[0], transform.Inputs[0]);
            graph.Connect(transform.Outputs[0], graph.Output.BaseColor);
            SlangCompileResult r = Compile(graph);
            Assert.False(r.HasErrors, Errors(r));
            Assert.Contains("WorldToObjectVector(ctx.localToWorld, ", r.Source);
            Assert.Contains("float3(2", r.Source); // スカラを 3 成分へ広げる(中間の記号に置かれることがある)

            var bad = new MaterialGraph();
            var uv = new TextureCoordinateNode();
            var badTransform = new TransformPositionNode();
            bad.Add(uv);
            bad.Add(badTransform);
            bad.Connect(uv.Outputs[0], badTransform.Inputs[0]);
            bad.Connect(badTransform.Outputs[0], bad.Output.BaseColor);
            Assert.True(Compile(bad).HasErrors);
        }

        [Fact]
        public void PositionOffsetMayUseObjectNodesWithoutMarkingTheSurface()
        {
            // 頂点段(VertexContext)も行列を持つ(ラスタの push 定数)。頂点段だけの使用は表面の焼きの印に入れない。
            var graph = new MaterialGraph();
            var origin = new ObjectPositionNode();
            var transform = new TransformVectorNode();
            graph.Add(origin);
            graph.Add(transform);
            graph.Connect(origin.Outputs[0], transform.Inputs[0]);
            graph.Connect(transform.Outputs[0], graph.Output.PositionOffset);

            SlangCompileResult r = Compile(graph);

            Assert.False(r.HasErrors, Errors(r));
            Assert.True(r.UsesVertexStage);
            Assert.Contains("WorldToObjectVector(ctx.localToWorld", r.Source);
            Assert.False(r.ContextReads.HasFlag(SurfaceContextReads.Object));
        }

        [Fact]
        public void OpacityMaskRejectsObjectNodesButMaskedBaseColorMayUseThem()
        {
            // マスク: VisBuffer のマスクの PS は行列を持たない(O5 まで)→ 経路に依らず拒否
            foreach (MaterialNode objectNode in new MaterialNode[] { new ObjectPositionNode(), new TransformPositionNode() })
            {
                var bad = new MaterialGraph();
                bad.Output.BlendMode = MaterialBlendMode.Masked;
                var dot = new DotNode();
                bad.Add(objectNode);
                bad.Add(dot);
                if (objectNode is TransformPositionNode)
                {
                    var world = new WorldPositionNode();
                    bad.Add(world);
                    bad.Connect(world.Outputs[0], objectNode.Inputs[0]);
                }
                bad.Connect(objectNode.Outputs[0], dot.Inputs[0]);
                bad.Connect(objectNode.Outputs[0], dot.Inputs[1]);
                bad.Connect(dot.Outputs[0], bad.Output.OpacityMask);
                SlangCompileResult badResult = Compile(bad);
                Assert.True(badResult.HasErrors, objectNode.Title);
                Assert.Contains(badResult.Diagnostics, d => d.Message.Contains("Opacity Mask"));
            }

            // Masked でも Base Color での使用は可
            var ok = new MaterialGraph();
            ok.Output.BlendMode = MaterialBlendMode.Masked;
            var origin = new ObjectPositionNode();
            var frac = new FracNode();
            var mask = new ConstantNode { Value = 1f };
            ok.Add(origin);
            ok.Add(frac);
            ok.Add(mask);
            ok.Connect(origin.Outputs[0], frac.Inputs[0]);
            ok.Connect(frac.Outputs[0], ok.Output.BaseColor);
            ok.Connect(mask.Outputs[0], ok.Output.OpacityMask);
            SlangCompileResult okResult = Compile(ok);
            Assert.False(okResult.HasErrors, Errors(okResult));
        }

        [Fact]
        public void BoundsRandomAndExposureEmitContextFieldsAndAreRecorded()
        {
            // 室内表現: (オブジェクト空間の位置 − 中心) ÷ 半分の大きさ + 乱数、発光は露出で割り戻す
            var graph = new MaterialGraph();
            var bounds = new ObjectBoundsNode();
            var random = new PerInstanceRandomNode();
            var exposure = new ExposureNode();
            var div = new DivideNode();
            var add = new AddNode();
            var mul = new MultiplyNode();
            foreach (MaterialNode n in new MaterialNode[] { bounds, random, exposure, div, add, mul })
            {
                graph.Add(n);
            }
            graph.Connect(bounds.Outputs[0], div.Inputs[0]);  // Center
            graph.Connect(bounds.Outputs[1], div.Inputs[1]);  // Extent
            graph.Connect(div.Outputs[0], add.Inputs[0]);
            graph.Connect(random.Outputs[0], add.Inputs[1]);
            graph.Connect(add.Outputs[0], graph.Output.BaseColor);
            graph.Connect(add.Outputs[0], mul.Inputs[0]);
            graph.Connect(exposure.Outputs[1], mul.Inputs[1]); // Inverse
            graph.Connect(mul.Outputs[0], graph.Output.Emissive);

            SlangCompileResult r = Compile(graph);

            Assert.False(r.HasErrors, Errors(r));
            Assert.Contains("ctx.objectBoundsCenter", r.Source);
            Assert.Contains("ctx.objectBoundsExtent", r.Source);
            Assert.Contains("ctx.instanceRandom", r.Source);
            Assert.Contains("(1.0 / max(ctx.exposure, 1.0e-8))", r.Source);
            Assert.True(r.ContextReads.HasFlag(SurfaceContextReads.Object));
        }

        [Fact]
        public void VertexStageAllowsBoundsAndRandomButNotExposure()
        {
            var ok = new MaterialGraph();
            var bounds = new ObjectBoundsNode();
            var random = new PerInstanceRandomNode();
            var mul = new MultiplyNode();
            foreach (MaterialNode n in new MaterialNode[] { bounds, random, mul })
            {
                ok.Add(n);
            }
            ok.Connect(bounds.Outputs[1], mul.Inputs[0]);
            ok.Connect(random.Outputs[0], mul.Inputs[1]);
            ok.Connect(mul.Outputs[0], ok.Output.PositionOffset);
            SlangCompileResult okResult = Compile(ok);
            Assert.False(okResult.HasErrors, Errors(okResult));
            Assert.Contains("ctx.objectBoundsExtent", okResult.Source);

            var bad = new MaterialGraph();
            var exposure = new ExposureNode();
            bad.Add(exposure);
            bad.Connect(exposure.Outputs[0], bad.Output.PositionOffset);
            SlangCompileResult badResult = Compile(bad);
            Assert.True(badResult.HasErrors);
            Assert.Contains(badResult.Diagnostics, d => d.Message.Contains("Exposure") && d.Message.Contains("頂点段"));
        }

        [Fact]
        public void OpacityMaskRejectsBoundsRandomAndExposure()
        {
            foreach (MaterialNode node in new MaterialNode[] { new ObjectBoundsNode(), new PerInstanceRandomNode(), new ExposureNode() })
            {
                var bad = new MaterialGraph();
                bad.Output.BlendMode = MaterialBlendMode.Masked;
                var dot = new DotNode();
                bad.Add(node);
                bad.Add(dot);
                bad.Connect(node.Outputs[0], dot.Inputs[0]);
                bad.Connect(node.Outputs[0], dot.Inputs[1]);
                bad.Connect(dot.Outputs[0], bad.Output.OpacityMask);
                SlangCompileResult r = Compile(bad);
                Assert.True(r.HasErrors, node.Title);
                Assert.Contains(r.Diagnostics, d => d.Message.Contains("Opacity Mask"));
            }
        }

        [Fact]
        public void TangentSpaceTransformEmitsFrameFunctionsAndIsSurfaceOnly()
        {
            // 室内のキューブマップ: カメラへの向きを接線空間へ(UE の Transform World → Tangent と同じ)
            var graph = new MaterialGraph();
            var view = new ViewDirectionNode();
            var toTangent = new TransformVectorNode { Direction = ObjectTransformDirection.WorldToTangent };
            var back = new TransformVectorNode { Direction = ObjectTransformDirection.TangentToWorld };
            foreach (MaterialNode n in new MaterialNode[] { view, toTangent, back })
            {
                graph.Add(n);
            }
            graph.Connect(view.Outputs[0], toTangent.Inputs[0]);
            graph.Connect(toTangent.Outputs[0], back.Inputs[0]);
            graph.Connect(back.Outputs[0], graph.Output.BaseColor);
            SlangCompileResult r = Compile(graph);
            Assert.False(r.HasErrors, Errors(r));
            Assert.Contains("WorldToTangentVector(ctx, ctx.viewDirWS)", r.Source);
            Assert.Contains("TangentToWorldVector(ctx, ", r.Source);
            Assert.True(r.ContextReads.HasFlag(SurfaceContextReads.Normal));
            Assert.Equal("Transform Vector (World → Tangent)", toTangent.Title);

            // 頂点段・位置は不可
            var vertex = new MaterialGraph();
            var v3 = new Vector3Node();
            var vt = new TransformVectorNode { Direction = ObjectTransformDirection.WorldToTangent };
            vertex.Add(v3);
            vertex.Add(vt);
            vertex.Connect(v3.Outputs[0], vt.Inputs[0]);
            vertex.Connect(vt.Outputs[0], vertex.Output.PositionOffset);
            Assert.True(Compile(vertex).HasErrors);

            var position = new MaterialGraph();
            var world = new WorldPositionNode();
            var pt = new TransformPositionNode { Direction = ObjectTransformDirection.WorldToTangent };
            position.Add(world);
            position.Add(pt);
            position.Connect(world.Outputs[0], pt.Inputs[0]);
            position.Connect(pt.Outputs[0], position.Output.BaseColor);
            Assert.True(Compile(position).HasErrors);
        }

        // 生成コードが ZenMaterial の関数・ctx.localToWorld と実際に噛み合う(表面と頂点段)。slangc で検証する(無ければ失敗)。
        [Fact]
        public void GraphUsingObjectNodesPassesSlangValidation()
        {
            var graph = new MaterialGraph();
            var world = new WorldPositionNode();
            var toObject = new TransformPositionNode();
            var toWorld = new TransformPositionNode { Direction = ObjectTransformDirection.ObjectToWorld };
            var origin = new ObjectPositionNode();
            var vector = new TransformVectorNode();
            var frac = new FracNode();
            foreach (MaterialNode n in new MaterialNode[] { world, toObject, toWorld, origin, vector, frac })
            {
                graph.Add(n);
            }
            graph.Connect(world.Outputs[0], toObject.Inputs[0]);
            graph.Connect(toObject.Outputs[0], toWorld.Inputs[0]);
            graph.Connect(toWorld.Outputs[0], frac.Inputs[0]);
            graph.Connect(frac.Outputs[0], graph.Output.BaseColor);
            graph.Connect(origin.Outputs[0], vector.Inputs[0]);
            graph.Connect(vector.Outputs[0], graph.Output.PositionOffset);
            // 範囲・乱数・露出(表面)も同じ検証に載せる。
            var bounds = new ObjectBoundsNode();
            var random = new PerInstanceRandomNode();
            var exposure = new ExposureNode();
            var mul = new MultiplyNode();
            var mul2 = new MultiplyNode();
            foreach (MaterialNode n in new MaterialNode[] { bounds, random, exposure, mul, mul2 })
            {
                graph.Add(n);
            }
            graph.Connect(bounds.Outputs[1], mul.Inputs[0]);
            graph.Connect(random.Outputs[0], mul.Inputs[1]);
            graph.Connect(mul.Outputs[0], mul2.Inputs[0]);
            graph.Connect(exposure.Outputs[1], mul2.Inputs[1]);
            graph.Connect(mul2.Outputs[0], graph.Output.Emissive);
            var tangent = new TransformVectorNode { Direction = ObjectTransformDirection.WorldToTangent };
            var viewDir = new ViewDirectionNode();
            graph.Add(tangent);
            graph.Add(viewDir);
            graph.Connect(viewDir.Outputs[0], tangent.Inputs[0]);
            graph.Connect(tangent.Outputs[0], graph.Output.Normal);

            SlangCompileResult compiled = Compile(graph);
            Assert.False(compiled.HasErrors, Errors(compiled));
            var validator = new SlangValidator();
            Assert.True(validator.IsAvailable, "slangc が見つからない(Setup で配置される)");
            IReadOnlyList<MaterialDiagnostic> diagnostics = validator.Validate(compiled);
            Assert.DoesNotContain(diagnostics, d => d.Severity == DiagnosticSeverity.Error);
            // 検証器の起動・一時ファイルの失敗は Warning で返る(= 検証していない)。それも失敗にする。
            Assert.DoesNotContain(diagnostics, d => d.Message.StartsWith("検証に失敗"));
        }
    }
}
