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
    /// 係数 × テクスチャ・チャネル・alphaMode・両面・emissive・clearcoat・normal scale・UV 変換・サンプラの寄せと既知の差。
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
        public void BlendModeIsTranslucentAndReportsTheUnlitGap()
        {
            (MaterialGraph graph, List<string> gaps) = Build(Gltf(m => { m.AlphaMode = "BLEND"; m.DoubleSided = true; }));
            Assert.Equal(MaterialBlendMode.Translucent, graph.Output.BlendMode);
            Assert.True(graph.Output.TwoSided);
            Assert.NotNull(Source(graph, graph.Output.Alpha));
            Assert.Contains(gaps, g => g.Contains("BLEND"));
        }

        [Fact]
        public void EmissiveIsFactorTimesStrengthTimesTextureAndOpaqueReportsTheGap()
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
            Assert.Equal((4f, 2f, 0f), (factor.X, factor.Y, factor.Z));
            Assert.IsType<TextureSampleNode>(Source(graph, multiply.Inputs[1])!.Owner);
            Assert.Contains(gaps, g => g.Contains("emissive"));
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
        public void TextureTransformAndSamplerAreAppliedAndUnsupportedOnesReported()
        {
            var textures = new GltfMaterialGraph.Textures(Albedo: AssetId.New());
            FbxSceneMaterial material = Gltf(m =>
            {
                m.AlbedoTexture = "a.png";
                m.Textures["albedo"] = new FbxSceneTextureInfo
                {
                    WrapS = FbxSceneTextureInfo.ClampToEdge,
                    WrapT = FbxSceneTextureInfo.MirroredRepeat,
                    MinFilter = FbxSceneTextureInfo.Nearest,
                    TexCoord = 1,
                    Transform = new FbxSceneTextureTransform { Offset = new[] { 0.5f, 0f }, Rotation = 0.25f, Scale = new[] { 2f, 3f } },
                };
            });
            (MaterialGraph graph, List<string> gaps) = Build(material, textures);
            TextureSampleNode sample = graph.Nodes.OfType<TextureSampleNode>().Single();
            Assert.Equal(TextureSamplerOverride.Clamp, sample.SamplerOverride); // U に寄せる
            var uv = Assert.IsType<CustomNode>(Source(graph, sample.Inputs.First(p => p.Name == "UV"))!.Owner);
            Assert.Contains("float2(2, 3)", uv.Code);
            Assert.Contains("0.25", uv.Code);
            Assert.Contains("float2(0.5, 0)", uv.Code);
            Assert.Contains(gaps, g => g.Contains("U/V"));
            Assert.Contains(gaps, g => g.Contains("Nearest"));
            Assert.Contains(gaps, g => g.Contains("TEXCOORD_1"));
        }

        [Fact]
        public void UnsupportedInputsAreReportedAsGaps()
        {
            (_, List<string> gaps) = Build(Gltf(m =>
            {
                m.OcclusionTexture = "ao.png";
                m.Unlit = true;
                m.Unsupported.Add("extension KHR_materials_sheen は未対応");
            }));
            Assert.Contains(gaps, g => g.Contains("occlusion"));
            Assert.Contains(gaps, g => g.Contains("unlit"));
            Assert.Contains(gaps, g => g.Contains("KHR_materials_sheen"));
        }
    }
}
