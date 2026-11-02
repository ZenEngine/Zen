using System;
using System.Collections.Generic;
using Xunit;
using ZenEditor.Core.Assets;
using ZenEditor.Material;
using ZenEditor.Material.Compiler;
using ZenEditor.Material.Model;
using ZenEditor.Mathematics;

namespace ZenEditor.Tests
{
    /// <summary>
    /// レイトレースの所在の解析(<see cref="RtSurfaceAnalysis"/>。Docs/Design/RayTracing.md §2.1)の契約:
    /// 「テクスチャ ≤ 1 × 動的係数 ≤ 1 × 定数」の積だけを受け、成分・UV・定数の積を正しく記録し、それ以外は受けない。
    /// </summary>
    public sealed class RtSurfaceAnalysisTests
    {
        private static readonly Guid AlbedoId = new("0f6c1d2a-3b4e-4f50-8a61-72839405a6b7");
        private static readonly Guid MaskId = new("1a2b3c4d-5e6f-4701-8293-a4b5c6d7e8f9");
        private static readonly Guid TintId = new("2b3c4d5e-6f70-4812-93a4-b5c6d7e8f901");
        private static readonly Guid ScaleId = new("3c4d5e6f-7081-4923-a4b5-c6d7e8f90123");

        private static readonly IReadOnlyList<MaterialTextureBinding> Textures = new[]
        {
            new MaterialTextureBinding(MaskId, "Mask", "mask", AssetId.New()),
            new MaterialTextureBinding(AlbedoId, "Albedo", "albedo", AssetId.New()),
        };

        private static MaterialExpr Sample(Guid id, string mask, int uvSet = 0)
        {
            var sample = new TextureSampleExpr(id, "T", AssetId.New(), new TexCoordExpr { Index = uvSet });
            return new SwizzleExpr(sample, mask, mask.Length == 1 ? MaterialValueType.Float1 : MaterialValueType.Float3);
        }

        private static MaterialExpr Mul(MaterialExpr a, MaterialExpr b, MaterialValueType type)
            => new BinaryExpr(BinaryOp.Multiply, a, b, type);

        private static ParamExpr Scalar(Guid id) => new(id, "S", MaterialValueType.Float1, 1.0f);

        private static ParamExpr Color(Guid id) => new(id, "C", MaterialValueType.Float4, new Vector4(1.0f, 1.0f, 1.0f, 1.0f));

        [Fact]
        public void TextureChannelOnlyRecordsTextureIndexChannelAndUv()
        {
            RtSourceAnalysis result = RtSurfaceAnalysis.AnalyzeScalar(Sample(MaskId, "g", uvSet: 1), Textures);
            Assert.True(result.Supported);
            Assert.Equal(0, result.TextureIndex);
            Assert.Equal(1, result.TextureChannel);
            Assert.Equal(1, result.UvSet);
            Assert.Equal(0, result.FactorComponentCount);
            Assert.Equal(1.0f, result.ConstantScale.X);
        }

        [Fact]
        public void NestedMultiplyIsFlattenedAndConstantsAreFolded()
        {
            // ((0.5 × Tex.a) × Scale) × 0.5 = テクスチャ 1 × 係数 1 × 定数 0.25。
            MaterialExpr expr = Mul(Mul(Mul(new ConstantExpr(0.5f), Sample(AlbedoId, "a"), MaterialValueType.Float1),
                Scalar(ScaleId), MaterialValueType.Float1), new ConstantExpr(0.5f), MaterialValueType.Float1);
            RtSourceAnalysis result = RtSurfaceAnalysis.AnalyzeScalar(expr, Textures);
            Assert.True(result.Supported, result.Reason);
            Assert.Equal(1, result.TextureIndex);
            Assert.Equal(3, result.TextureChannel);
            Assert.Equal(ScaleId, result.FactorParameterId);
            Assert.Equal(0, result.FactorComponent);
            Assert.Equal(1, result.FactorComponentCount);
            Assert.Equal(0.25f, result.ConstantScale.X);
        }

        [Fact]
        public void ColorTextureTimesVectorParameterReadsRgb()
        {
            MaterialExpr expr = Mul(Sample(AlbedoId, "rgb"), new SwizzleExpr(Color(TintId), "rgb", MaterialValueType.Float3),
                MaterialValueType.Float3);
            RtSourceAnalysis result = RtSurfaceAnalysis.AnalyzeColor(expr, Textures);
            Assert.True(result.Supported, result.Reason);
            Assert.Equal(1, result.TextureIndex);
            Assert.Equal(TintId, result.FactorParameterId);
            Assert.Equal(3, result.FactorComponentCount);
        }

        [Fact]
        public void ParameterComponentSwizzleRecordsTheComponent()
        {
            // マスク = Tex.r × Tint.w(ベクトルパラメータの 4 成分目)。
            MaterialExpr expr = Mul(Sample(MaskId, "r"), new SwizzleExpr(Color(TintId), "w", MaterialValueType.Float1),
                MaterialValueType.Float1);
            RtSourceAnalysis result = RtSurfaceAnalysis.AnalyzeScalar(expr, Textures);
            Assert.True(result.Supported, result.Reason);
            Assert.Equal(TintId, result.FactorParameterId);
            Assert.Equal(3, result.FactorComponent);
            Assert.Equal(1, result.FactorComponentCount);
        }

        [Fact]
        public void ScalarParameterBroadcastToColorIsOneComponent()
        {
            // ベースカラー = Tex.rgb × float3(Scale)(型変換 = ブロードキャストは素通し)。
            MaterialExpr expr = Mul(Sample(AlbedoId, "rgb"), new ConvertExpr(Scalar(ScaleId), MaterialValueType.Float3),
                MaterialValueType.Float3);
            RtSourceAnalysis result = RtSurfaceAnalysis.AnalyzeColor(expr, Textures);
            Assert.True(result.Supported, result.Reason);
            Assert.Equal(1, result.FactorComponentCount);
        }

        [Fact]
        public void ConstantColorWithoutTextureIsSupported()
        {
            MaterialExpr expr = new CallExpr("float3",
                new MaterialExpr[] { new ConstantExpr(0.2f), new ConstantExpr(0.4f), new ConstantExpr(0.6f) }, MaterialValueType.Float3);
            RtSourceAnalysis result = RtSurfaceAnalysis.AnalyzeColor(expr, Textures);
            Assert.True(result.Supported, result.Reason);
            Assert.Equal(-1, result.TextureIndex);
            Assert.Equal(0, result.FactorComponentCount);
            Assert.Equal((0.2f, 0.4f, 0.6f), (result.ConstantScale.X, result.ConstantScale.Y, result.ConstantScale.Z));
        }

        [Fact]
        public void TwoTexturesAreRejected()
        {
            MaterialExpr expr = Mul(Sample(AlbedoId, "a"), Sample(MaskId, "r"), MaterialValueType.Float1);
            Assert.False(RtSurfaceAnalysis.AnalyzeScalar(expr, Textures).Supported);
        }

        [Fact]
        public void TwoParametersAreRejected()
        {
            MaterialExpr expr = Mul(Mul(Sample(AlbedoId, "a"), Scalar(ScaleId), MaterialValueType.Float1),
                new SwizzleExpr(Color(TintId), "x", MaterialValueType.Float1), MaterialValueType.Float1);
            Assert.False(RtSurfaceAnalysis.AnalyzeScalar(expr, Textures).Supported);
        }

        [Fact]
        public void AddOrComputedUvIsRejected()
        {
            MaterialExpr add = new BinaryExpr(BinaryOp.Add, Sample(AlbedoId, "a"), new ConstantExpr(0.1f), MaterialValueType.Float1);
            Assert.False(RtSurfaceAnalysis.AnalyzeScalar(add, Textures).Supported);

            var scaledUv = new BinaryExpr(BinaryOp.Multiply, new TexCoordExpr(), new ConstantExpr(2.0f), MaterialValueType.Float2);
            MaterialExpr tiled = new SwizzleExpr(new TextureSampleExpr(AlbedoId, "T", AssetId.New(), scaledUv), "a", MaterialValueType.Float1);
            Assert.False(RtSurfaceAnalysis.AnalyzeScalar(tiled, Textures).Supported);
        }

        [Fact]
        public void TextureMissingFromTableIsRejected()
        {
            Assert.False(RtSurfaceAnalysis.AnalyzeScalar(Sample(Guid.NewGuid(), "a"), Textures).Supported);
        }

        [Fact]
        public void NullExpressionIsUnsupported()
        {
            Assert.False(RtSurfaceAnalysis.AnalyzeScalar(null, Textures).Supported);
        }

        [Fact]
        public void GltfMaskMaterialCompilesToTextureAlphaTimesFactor()
        {
            // 取り込み経路の実グラフ: glTF の MASK(alpha = baseColorFactor.a 0.5 × テクスチャ.a)。
            var textures = new GltfMaterialGraph.Textures(Albedo: AssetId.New());
            var material = new FbxSceneMaterial
            {
                Name = "M", MaterialModel = "gltf", BaseColor = new[] { 1f, 0.5f, 0.25f, 0.5f }, Roughness = 1f, Metallic = 0f,
                AlphaMode = "MASK", AlphaCutoff = 0.25f,
            };
            MaterialGraph graph = GltfMaterialGraph.Build(material, textures, _ => { });
            SlangCompileResult compiled = new SlangMaterialCompiler().Compile(graph);
            Assert.False(compiled.HasErrors);

            Assert.True(compiled.RtOpacity.Supported, compiled.RtOpacity.Reason);
            Assert.True(compiled.RtOpacity.TextureIndex >= 0);
            Assert.Equal(3, compiled.RtOpacity.TextureChannel);
            Assert.Equal(0.5f, compiled.RtOpacity.ConstantScale.X);

            Assert.True(compiled.RtBaseColor.Supported, compiled.RtBaseColor.Reason);
            Assert.Equal(compiled.RtOpacity.TextureIndex, compiled.RtBaseColor.TextureIndex);
            Assert.False(compiled.RtOpacity.VertexColor);
            Assert.False(compiled.RtBaseColor.VertexColor);
        }

        [Fact]
        public void GltfMaskMaterialWithVertexColorMultipliesVertexColor()
        {
            // 取り込み経路の実グラフ: COLOR_0 を持つ glTF の MASK(alpha = テクスチャ.a × 頂点カラー.a、色 = テクスチャ.rgb × 頂点カラー.rgb)。
            // c01(Venice)の葉の 12 マテリアルがこの形で、2026-11-01 まで解析に通らず RT で不透明として当たっていた(MeshletCookQuality.md §60)。
            var textures = new GltfMaterialGraph.Textures(Albedo: AssetId.New());
            var material = new FbxSceneMaterial
            {
                Name = "M", MaterialModel = "gltf", BaseColor = new[] { 1f, 1f, 1f, 1f }, Roughness = 1f, Metallic = 0f,
                AlphaMode = "MASK", AlphaCutoff = 0.5f, UsesVertexColor = true,
            };
            MaterialGraph graph = GltfMaterialGraph.Build(material, textures, _ => { });
            SlangCompileResult compiled = new SlangMaterialCompiler().Compile(graph);
            Assert.False(compiled.HasErrors);

            Assert.True(compiled.RtOpacity.Supported, compiled.RtOpacity.Reason);
            Assert.True(compiled.RtOpacity.VertexColor);
            Assert.True(compiled.RtOpacity.TextureIndex >= 0);
            Assert.Equal(3, compiled.RtOpacity.TextureChannel);
            Assert.Equal(1.0f, compiled.RtOpacity.ConstantScale.X);

            Assert.True(compiled.RtBaseColor.Supported, compiled.RtBaseColor.Reason);
            Assert.True(compiled.RtBaseColor.VertexColor);
        }

        [Fact]
        public void VertexColorTermIsRecordedOnlyForTheComponentTheRuntimeMultiplies()
        {
            MaterialExpr alpha = Mul(Sample(AlbedoId, "a"), new VertexColorExpr("a", MaterialValueType.Float1), MaterialValueType.Float1);
            RtSourceAnalysis mask = RtSurfaceAnalysis.AnalyzeScalar(alpha, Textures);
            Assert.True(mask.Supported, mask.Reason);
            Assert.True(mask.VertexColor);

            // RGBA 全体のスウィズルも同じ(Vertex Color ノードの RGBA 出力 → .a)。
            MaterialExpr swizzled = Mul(Sample(AlbedoId, "a"),
                new SwizzleExpr(new VertexColorExpr("", MaterialValueType.Float4), "a", MaterialValueType.Float1), MaterialValueType.Float1);
            Assert.True(RtSurfaceAnalysis.AnalyzeScalar(swizzled, Textures).VertexColor);

            MaterialExpr color = Mul(Sample(AlbedoId, "rgb"), new VertexColorExpr("rgb", MaterialValueType.Float3), MaterialValueType.Float3);
            RtSourceAnalysis baseColor = RtSurfaceAnalysis.AnalyzeColor(color, Textures);
            Assert.True(baseColor.Supported, baseColor.Reason);
            Assert.True(baseColor.VertexColor);

            // 実行時はマスクに a しか掛けない = 別の成分(r)のマスクは受けない。2 つ目の頂点カラーも受けない。
            MaterialExpr red = Mul(Sample(AlbedoId, "a"), new VertexColorExpr("r", MaterialValueType.Float1), MaterialValueType.Float1);
            Assert.False(RtSurfaceAnalysis.AnalyzeScalar(red, Textures).Supported);
            MaterialExpr twice = Mul(alpha, new VertexColorExpr("a", MaterialValueType.Float1), MaterialValueType.Float1);
            Assert.False(RtSurfaceAnalysis.AnalyzeScalar(twice, Textures).Supported);
        }
    }
}
