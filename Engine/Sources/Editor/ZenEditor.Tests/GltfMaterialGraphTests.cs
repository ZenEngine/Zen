using System;
using System.Collections.Generic;
using System.Linq;
using Xunit;
using ZenEditor.Core.Assets;
using ZenEditor.Material;
using ZenEditor.Material.Model;
using ZenEditor.Material.Model.Nodes;

namespace ZenEditor.Tests
{
    /// <summary>
    /// glTF のマテリアル → マテリアルグラフ(<see cref="GltfMaterialGraph"/>。Docs/Design/GltfFeatureTests.md §5.3)の契約:
    /// 係数 × テクスチャ・チャネル・alphaMode・両面・emissive・occlusion・unlit・clearcoat・normal scale・UV 変換・サンプラの寄せと既知の差。
    /// 両描画経路が同じ誤ったマテリアルを使うと RenderCheck の経路比較では見えないので、生成結果をここで固定する。
    /// </summary>
    public sealed class GltfMaterialGraphTests
    {
        private static FbxSceneMaterial Gltf(Action<FbxSceneMaterial>? configure = null)
        {
            var material = new FbxSceneMaterial { Name = "M", MaterialModel = "gltf", BaseColor = new[] { 1f, 1f, 1f, 1f }, Roughness = 1f, Metallic = 1f };
            configure?.Invoke(material);
            return material;
        }

        private static (MaterialGraph Graph, List<string> Gaps) Build(FbxSceneMaterial material, GltfMaterialGraph.Textures? textures = null)
        {
            var gaps = new List<string>();
            MaterialGraph graph = GltfMaterialGraph.Build(material, textures ?? new GltfMaterialGraph.Textures(), gaps.Add);
            return (graph, gaps);
        }

        /// <summary>入力ピンへ繋がっている出力ピン(無ければ null)。</summary>
        private static NodePin? Source(MaterialGraph graph, NodePin input) => graph.ConnectionTo(input)?.From;

        /// <summary>乗算ノードなら (定数の値, もう片方の出力ピン)。</summary>
        private static (float Constant, NodePin Other) SplitMultiply(MaterialGraph graph, NodePin multiplyOut)
        {
            var multiply = Assert.IsType<MultiplyNode>(multiplyOut.Owner);
            NodePin a = Source(graph, multiply.Inputs[0])!;
            NodePin b = Source(graph, multiply.Inputs[1])!;
            NodePin constantPin = a.Owner is ConstantNode ? a : b;
            NodePin other = ReferenceEquals(constantPin, a) ? b : a;
            return (Assert.IsType<ConstantNode>(constantPin.Owner).Value, other);
        }

        [Fact]
        public void MetallicRoughnessFactorsMultiplyTheTextureChannels()
        {
            var textures = new GltfMaterialGraph.Textures(MetallicRoughness: AssetId.New());
            (MaterialGraph graph, _) = Build(Gltf(m =>
            {
                m.Roughness = 0.5f;
                m.Metallic = 0.25f;
                m.RoughnessTexture = "mr.png";
                m.RoughnessChannel = "g";
                m.MetallicChannel = "b";
            }), textures);

            (float roughnessFactor, NodePin roughnessChannel) = SplitMultiply(graph, Source(graph, graph.Output.Roughness)!);
            (float metallicFactor, NodePin metallicChannel) = SplitMultiply(graph, Source(graph, graph.Output.Metallic)!);
            Assert.Equal(0.5f, roughnessFactor);
            Assert.Equal(0.25f, metallicFactor);
            Assert.Equal("G", roughnessChannel.Name);
            Assert.Equal("B", metallicChannel.Name);
            Assert.Same(roughnessChannel.Owner, metallicChannel.Owner); // 1 枚のテクスチャ
        }

        [Fact]
        public void UnitFactorsConnectTheTextureDirectly()
        {
            var textures = new GltfMaterialGraph.Textures(Albedo: AssetId.New(), MetallicRoughness: AssetId.New());
            (MaterialGraph graph, _) = Build(Gltf(m => { m.RoughnessChannel = "g"; m.MetallicChannel = "b"; }), textures);
            Assert.IsType<TextureSampleNode>(Source(graph, graph.Output.BaseColor)!.Owner);
            Assert.IsType<TextureSampleNode>(Source(graph, graph.Output.Roughness)!.Owner);
            Assert.DoesNotContain(graph.Nodes, n => n is MultiplyNode);
        }

        [Fact]
        public void BaseColorFactorWithoutTextureIsAConstant()
        {
            (MaterialGraph graph, _) = Build(Gltf(m => m.BaseColor = new[] { 0.5f, 0.25f, 0.125f, 1f }));
            var color = Assert.IsType<Vector3Node>(Source(graph, graph.Output.BaseColor)!.Owner);
            Assert.Equal((0.5f, 0.25f, 0.125f), (color.X, color.Y, color.Z));
        }

        [Fact]
        public void MaskModeSetsClipAndOpacityMaskFromAlpha()
        {
            var textures = new GltfMaterialGraph.Textures(Albedo: AssetId.New());
            (MaterialGraph graph, _) = Build(Gltf(m => { m.AlphaMode = "MASK"; m.AlphaCutoff = 0.25f; m.BaseColor = new[] { 1f, 1f, 1f, 0.5f }; }), textures);
            Assert.Equal(MaterialBlendMode.Masked, graph.Output.BlendMode);
            Assert.Equal(0.25f, graph.Output.OpacityMaskClipValue);
            (float alphaFactor, NodePin textureAlpha) = SplitMultiply(graph, Source(graph, graph.Output.OpacityMask)!);
            Assert.Equal(0.5f, alphaFactor);
            Assert.Equal("A", textureAlpha.Name);
        }

        [Fact]
        public void BlendModeIsTranslucentWithoutAGap()
        {
            (MaterialGraph graph, List<string> gaps) = Build(Gltf(m => { m.AlphaMode = "BLEND"; m.DoubleSided = true; }));
            Assert.Equal(MaterialBlendMode.Translucent, graph.Output.BlendMode);
            Assert.True(graph.Output.TwoSided);
            Assert.NotNull(Source(graph, graph.Output.Alpha));
            Assert.DoesNotContain(gaps, g => g.Contains("BLEND")); // 半透明も不透明と同じ式で照らす
        }

        [Fact]
        public void EmissiveIsFactorTimesStrengthTimesTextureAndOpaqueHasNoGap()
        {
            var textures = new GltfMaterialGraph.Textures(Emissive: AssetId.New());
            (MaterialGraph graph, List<string> gaps) = Build(Gltf(m =>
            {
                m.Emissive = new[] { 1f, 0.5f, 0f };
                m.EmissiveStrength = 4f;
                m.EmissiveTexture = "e.png";
            }), textures);
            var multiply = Assert.IsType<MultiplyNode>(Source(graph, graph.Output.Emissive)!.Owner);
            var factor = Assert.IsType<Vector3Node>(Source(graph, multiply.Inputs[0])!.Owner);
            float u = GltfMaterialGraph.EmissiveUnit;
            Assert.Equal((4f * u, 2f * u, 0f), (factor.X, factor.Y, factor.Z));
            Assert.IsType<TextureSampleNode>(Source(graph, multiply.Inputs[1])!.Owner);
            Assert.DoesNotContain(gaps, g => g.Contains("emissive")); // 不透明のエミッシブは G-Buffer3 で描かれる
        }

        [Fact]
        public void OcclusionStrengthOneWiresTheRedChannel()
        {
            var textures = new GltfMaterialGraph.Textures(Occlusion: AssetId.New());
            (MaterialGraph graph, List<string> gaps) = Build(Gltf(m => m.OcclusionTexture = "ao.png"), textures);
            NodePin r = Source(graph, graph.Output.AmbientOcclusion)!;
            Assert.IsType<TextureSampleNode>(r.Owner);
            Assert.Equal("R", r.Name);
            Assert.DoesNotContain(gaps, g => g.Contains("occlusion"));
        }

        [Fact]
        public void OcclusionStrengthScalesTowardOne()
        {
            var textures = new GltfMaterialGraph.Textures(Occlusion: AssetId.New());
            (MaterialGraph graph, _) = Build(Gltf(m => { m.OcclusionTexture = "ao.png"; m.OcclusionStrength = 0.5f; }), textures);
            var custom = Assert.IsType<CustomNode>(Source(graph, graph.Output.AmbientOcclusion)!.Owner);
            Assert.Contains("1.0 + 0.5 * (R - 1.0)", custom.Code); // glTF: 1 + strength · (R − 1)
            Assert.IsType<TextureSampleNode>(Source(graph, custom.Inputs[0])!.Owner);
        }

        [Fact]
        public void OcclusionStrengthZeroIsNotWired()
        {
            var textures = new GltfMaterialGraph.Textures(Occlusion: AssetId.New());
            (MaterialGraph graph, _) = Build(Gltf(m => { m.OcclusionTexture = "ao.png"; m.OcclusionStrength = 0f; }), textures);
            Assert.Null(Source(graph, graph.Output.AmbientOcclusion));
        }

        [Fact]
        public void UnlitOpaqueWiresBaseColorToEmissive()
        {
            var textures = new GltfMaterialGraph.Textures(Albedo: AssetId.New(), Normal: AssetId.New(), Occlusion: AssetId.New());
            (MaterialGraph graph, List<string> gaps) = Build(Gltf(m =>
            {
                m.Unlit = true;
                m.AlphaMode = "MASK";
                m.BaseColor = new[] { 0.5f, 1f, 1f, 1f };
                m.NormalTexture = "n.png";
                m.OcclusionTexture = "ao.png";
            }), textures);
            Assert.Equal(MaterialShadingModel.Unlit, graph.Output.ShadingModel);
            Assert.Equal(MaterialBlendMode.Masked, graph.Output.BlendMode);
            // (係数 × テクスチャ) × glTF の発光単位
            var unit = Assert.IsType<MultiplyNode>(Source(graph, graph.Output.Emissive)!.Owner);
            Assert.Equal(GltfMaterialGraph.EmissiveUnit, Assert.IsType<ConstantNode>(Source(graph, unit.Inputs[1])!.Owner).Value);
            var multiply = Assert.IsType<MultiplyNode>(Source(graph, unit.Inputs[0])!.Owner);
            Assert.IsType<TextureSampleNode>(Source(graph, multiply.Inputs[1])!.Owner);
            Assert.Null(Source(graph, graph.Output.BaseColor));
            Assert.Null(Source(graph, graph.Output.Normal)); // ライティング入力は使わない
            Assert.Null(Source(graph, graph.Output.AmbientOcclusion));
            Assert.NotNull(Source(graph, graph.Output.OpacityMask));
            Assert.DoesNotContain(gaps, g => g.Contains("unlit"));
        }

        [Fact]
        public void UnlitBlendIsUnlitTranslucent()
        {
            // 半透明の forward も Unlit を持つ(emissive × opacity だけ)。黒ベースの回避策は使わない。
            (MaterialGraph graph, _) = Build(Gltf(m => { m.Unlit = true; m.AlphaMode = "BLEND"; }));
            Assert.Equal(MaterialBlendMode.Translucent, graph.Output.BlendMode);
            Assert.Equal(MaterialShadingModel.Unlit, graph.Output.ShadingModel);
            Assert.NotNull(Source(graph, graph.Output.Emissive));
            Assert.NotNull(Source(graph, graph.Output.Alpha));
        }

        [Fact]
        public void ClearcoatWiresAmountAndRoughness()
        {
            var textures = new GltfMaterialGraph.Textures(Clearcoat: AssetId.New());
            (MaterialGraph graph, _) = Build(Gltf(m =>
            {
                m.HasClearcoat = true;
                m.Clearcoat = 0.75f;
                m.ClearcoatRoughness = 0.2f;
                m.ClearcoatTexture = "c.png";
            }), textures);
            Assert.Equal(MaterialShadingModel.ClearCoat, graph.Output.ShadingModel);
            (float amount, NodePin channel) = SplitMultiply(graph, Source(graph, graph.Output.ClearCoat)!);
            Assert.Equal(0.75f, amount);
            Assert.Equal("R", channel.Name);
            Assert.Equal(0.2f, Assert.IsType<ConstantNode>(Source(graph, graph.Output.ClearCoatRoughness)!.Owner).Value);
        }

        [Fact]
        public void NormalScaleOneIsDirectZeroIsFlatOtherwiseRescaled()
        {
            var textures = new GltfMaterialGraph.Textures(Normal: AssetId.New());
            (MaterialGraph one, _) = Build(Gltf(m => { m.NormalTexture = "n.png"; m.NormalScale = 1f; }), textures);
            Assert.IsType<TextureSampleNode>(Source(one, one.Output.Normal)!.Owner);

            (MaterialGraph zero, _) = Build(Gltf(m => { m.NormalTexture = "n.png"; m.NormalScale = 0f; }), textures);
            Assert.Null(Source(zero, zero.Output.Normal));
            Assert.DoesNotContain(zero.Nodes, n => n is TextureSampleNode);

            (MaterialGraph half, _) = Build(Gltf(m => { m.NormalTexture = "n.png"; m.NormalScale = 0.5f; }), textures);
            var custom = Assert.IsType<CustomNode>(Source(half, half.Output.Normal)!.Owner);
            Assert.Contains("0.5", custom.Code);
            Assert.Contains("normalize", custom.Code);
        }

        [Fact]
        public void TextureTransformAndSamplerAreAppliedAndTexCoord1Reported()
        {
            var textures = new GltfMaterialGraph.Textures(Albedo: AssetId.New());
            FbxSceneMaterial material = Gltf(m =>
            {
                m.AlbedoTexture = "a.png";
                m.Textures["albedo"] = new FbxSceneTextureInfo
                {
                    WrapS = FbxSceneTextureInfo.ClampToEdge,
                    WrapT = FbxSceneTextureInfo.MirroredRepeat,
                    MagFilter = FbxSceneTextureInfo.Nearest,
                    MinFilter = FbxSceneTextureInfo.Nearest,
                    TexCoord = 1,
                    Transform = new FbxSceneTextureTransform { Offset = new[] { 0.5f, 0f }, Rotation = 0.25f, Scale = new[] { 2f, 3f } },
                };
            });
            (MaterialGraph graph, List<string> gaps) = Build(material, textures);
            TextureSampleNode sample = graph.Nodes.OfType<TextureSampleNode>().Single();
            Assert.Equal(TextureSamplerOverride.Clamp, sample.SamplerOverride);   // U = wrapS
            Assert.Equal(TextureSamplerOverride.Mirror, sample.SamplerOverrideV); // V = wrapT(U と違うときだけ明示)
            Assert.Equal(TextureFilterOverride.NearestNoMips, sample.SamplerFilter); // min = NEAREST = mip を使わない
            var uv = Assert.IsType<CustomNode>(Source(graph, sample.Inputs.First(p => p.Name == "UV"))!.Owner);
            Assert.Contains("float2(2, 3)", uv.Code);
            Assert.Contains("0.25", uv.Code);
            Assert.Contains("float2(0.5, 0)", uv.Code);
            // texCoord 1 = UV1(変換の入力が Texture Coordinate(UV1))。既知の差にしない(VertexColorUv1.md §3.4)。
            var uvSource = Assert.IsType<TextureCoordinateNode>(Source(graph, uv.Inputs[0])!.Owner);
            Assert.Equal(TextureCoordinateIndex.UV1, uvSource.CoordinateIndex);
            Assert.DoesNotContain(gaps, g => g.Contains("U/V") || g.Contains("Nearest"));
            Assert.DoesNotContain(gaps, g => g.Contains("TEXCOORD"));
        }

        [Fact]
        public void TexCoord1WithoutTransformConnectsUv1Directly()
        {
            // 変換なしの UV1 は Texture Coordinate(UV1)を直結(コンパイラが解析的勾配で読む形)。TEXCOORD_2 以上は既知の差。
            var textures = new GltfMaterialGraph.Textures(Albedo: AssetId.New(), Emissive: AssetId.New());
            (MaterialGraph graph, List<string> gaps) = Build(Gltf(m =>
            {
                m.AlbedoTexture = "a.png";
                m.EmissiveTexture = "e.png";
                m.Emissive = new[] { 1f, 1f, 1f };
                m.Textures["albedo"] = new FbxSceneTextureInfo { TexCoord = 1 };
                m.Textures["emissive"] = new FbxSceneTextureInfo { TexCoord = 2 };
            }), textures);
            TextureSampleNode albedo = graph.Nodes.OfType<TextureSampleNode>().Single(s => s.ParameterName == "BaseColor");
            var uv1 = Assert.IsType<TextureCoordinateNode>(Source(graph, albedo.Inputs.First(p => p.Name == "UV"))!.Owner);
            Assert.Equal(TextureCoordinateIndex.UV1, uv1.CoordinateIndex);
            TextureSampleNode emissive = graph.Nodes.OfType<TextureSampleNode>().Single(s => s.ParameterName != "BaseColor");
            Assert.Null(Source(graph, emissive.Inputs.First(p => p.Name == "UV"))); // UV0 で代用 = 未接続
            Assert.Contains(gaps, g => g.Contains("TEXCOORD_2"));
            Assert.DoesNotContain(gaps, g => g.Contains("TEXCOORD_1"));
        }

        [Fact]
        public void VertexColorMultipliesBaseColorAndAlpha()
        {
            // glTF の仕様: COLOR_0 は baseColor(rgb)と alpha に掛かる。持たないマテリアルはノードを置かない(従来と同じグラフ)。
            (MaterialGraph plain, _) = Build(Gltf(m => m.AlphaMode = "BLEND"));
            Assert.Empty(plain.Nodes.OfType<VertexColorNode>());

            (MaterialGraph graph, _) = Build(Gltf(m => { m.UsesVertexColor = true; m.AlphaMode = "BLEND"; }));
            VertexColorNode vertexColor = Assert.Single(graph.Nodes.OfType<VertexColorNode>());
            NodePin baseColor = Source(graph, graph.Output.BaseColor)!;
            Assert.IsType<MultiplyNode>(baseColor.Owner);
            Assert.Contains(graph.Connections, c => c.To.Owner == baseColor.Owner && c.From == vertexColor.Outputs.First(p => p.Name == "RGB"));
            NodePin alpha = Source(graph, graph.Output.Alpha)!;
            Assert.IsType<MultiplyNode>(alpha.Owner);
            Assert.Contains(graph.Connections, c => c.To.Owner == alpha.Owner && c.From == vertexColor.Outputs.First(p => p.Name == "A"));
        }

        [Fact]
        public void NormalMapOnUv1ReportsTangentSpaceGap()
        {
            var textures = new GltfMaterialGraph.Textures(Normal: AssetId.New());
            (_, List<string> gaps) = Build(Gltf(m =>
            {
                m.NormalTexture = "n.png";
                m.Textures["normal"] = new FbxSceneTextureInfo { TexCoord = 1 };
            }), textures);
            Assert.Contains(gaps, g => g.Contains("接空間は UV0 基準"));
        }

        [Fact]
        public void NearestMipmapNearestKeepsMips()
        {
            var textures = new GltfMaterialGraph.Textures(Albedo: AssetId.New());
            (MaterialGraph graph, List<string> gaps) = Build(Gltf(m =>
            {
                m.AlbedoTexture = "a.png";
                m.Textures["albedo"] = new FbxSceneTextureInfo
                {
                    MagFilter = FbxSceneTextureInfo.Nearest,
                    MinFilter = FbxSceneTextureInfo.NearestMipmapNearest,
                };
            }), textures);
            Assert.Equal(TextureFilterOverride.Nearest, graph.Nodes.OfType<TextureSampleNode>().Single().SamplerFilter);
            Assert.DoesNotContain(gaps, g => g.Contains("フィルタ"));
        }

        [Fact]
        public void MixedNearestAndLinearFallsBackToLinearWithAGap()
        {
            var textures = new GltfMaterialGraph.Textures(Albedo: AssetId.New());
            (MaterialGraph graph, List<string> gaps) = Build(Gltf(m =>
            {
                m.AlbedoTexture = "a.png";
                m.Textures["albedo"] = new FbxSceneTextureInfo { MagFilter = 9729, MinFilter = FbxSceneTextureInfo.NearestMipmapLinear };
            }), textures);
            Assert.Equal(TextureFilterOverride.Inherit, graph.Nodes.OfType<TextureSampleNode>().Single().SamplerFilter);
            Assert.Contains(gaps, g => g.Contains("フィルタ"));
        }

        [Fact]
        public void SameWrapOnBothAxesLeavesVInherited()
        {
            var textures = new GltfMaterialGraph.Textures(Albedo: AssetId.New());
            (MaterialGraph graph, _) = Build(Gltf(m =>
            {
                m.AlbedoTexture = "a.png";
                m.Textures["albedo"] = new FbxSceneTextureInfo
                {
                    WrapS = FbxSceneTextureInfo.ClampToEdge,
                    WrapT = FbxSceneTextureInfo.ClampToEdge,
                };
            }), textures);
            TextureSampleNode sample = graph.Nodes.OfType<TextureSampleNode>().Single();
            Assert.Equal(TextureSamplerOverride.Clamp, sample.SamplerOverride);
            Assert.Equal(TextureSamplerOverride.Inherit, sample.SamplerOverrideV); // = U と同じ
            Assert.Equal(TextureFilterOverride.Inherit, sample.SamplerFilter);
        }

        [Fact]
        public void UnsupportedInputsAreReportedAsGaps()
        {
            (_, List<string> gaps) = Build(Gltf(m => m.Unsupported.Add("extension KHR_materials_sheen は未対応")));
            Assert.Contains(gaps, g => g.Contains("KHR_materials_sheen"));
        }
    }
}
