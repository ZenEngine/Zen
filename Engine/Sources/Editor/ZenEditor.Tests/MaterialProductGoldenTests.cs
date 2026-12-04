using System;
using Xunit;
using ZenEditor.Generated.Cpp;

namespace ZenEditor.Tests
{
    /// <summary>
    /// AssetSystemV2 N5: MaterialProduct blob の golden fixture(言語境界の交換契約)。
    /// 同一バイト列を C++ 側テスト(EngineTests/MaterialProductBlobTest.cpp)が ProductBlobView で読む。
    /// writer は schema.json(HeaderTool の layout 計算)から生成されるため、C++ 宣言を変えると
    /// ProductVersion ごとバイト列が変わる — その時は両側 fixture を同時更新する。同じバイト列の複製が
    /// EngineTests/DynamicMaterialInstanceTest.cpp・RenderIntegrationTests/DynamicMaterialTextureWaitTest.cpp・
    /// ScriptingTests/ScriptDynamicMaterialTest.cpp・RenderIntegrationTests/SubsurfaceProfileBindingTest.cpp にもある(版が古いと読み込み拒否で落ちる)ので一緒に置き換える。
    /// </summary>
    public sealed class MaterialProductGoldenTests
    {
        private const string GoldenHex =
            "505A52422237E4939800000020020000A800000008000000000000000100000002000000B0000000020000004001000002000000010000000000803E0300000004000000050000000600000007000000000000000800000090010000000000009001000003000000000000000000000000000000000000002002000000000000200200000000000000000000000000000000000000000000000000000900000025000000000000004341464542414245180000000000000044443333222211118888777766665555AAAA000000000000BBBB0000000000003001000006000000010002020000000000000000000000001C0000000000000001000000000000000200000000000000CCCC000000000000DDDD000000000000360100000600000003020000000000000000000000000000416C6265646F4E6F726D616C000000000807060504030201100F0E0D0C0B0A09800100000900000000000000010000001817161514131211201F1E1D1C1B1A1989010000040000000400000003000000526F7567686E65737354696E7400000001000000000000001817161514131211201F1E1D1C1B1A19000300000000003F0000003F0000003F0000000000000000010003000000000000000000000000000000000000000000000000000000803F0000803F0000803F000000000000000000FF00000000000000000000000000000000000000000000000000000000803F0000803F0000803F0000000000000000";

        [Fact]
        public void GeneratedWriter_MatchesGoldenBytes()
        {
            var writer = new MaterialProductWriter
            {
                SourceHash = "CAFEBABE",
                ParamBlockChunk = 0,
                PixelShaderChunk = 1,
                ResolveShaderChunk = 2,
                ShadowShaderChunk = 3,         // Masked のみ存在(Opaque は 0xFFFFFFFF)
                ShadowDistanceShaderChunk = 4, // 同上(ポイントライト距離マップ用)
                VisBufferMaskShaderChunk = 5,  // 同上(VisBuffer マスクラスタ用)
                VertexShaderChunk = 6,         // WPO のみ存在(無しは 0xFFFFFFFF)
                ForwardShaderChunk = 7,        // Translucent/Additive のみ存在(無しは 0xFFFFFFFF)
                ParticleShaderChunk = 8,       // 同上(エフェクトの粒用。任意)
                SurfaceBakeShaderChunk = 9,    // RT のヒット面の焼き CS(全モード・任意。RtSurfaceBake.md)
                SurfaceContextReads = 0x25,    // Time | WorldPosition | Uv0(kMaterialSurfaceRead*)
                BlendMode = 1,                 // Masked
                OpacityMaskClipValue = 0.25f,
            };
            writer.Textures.Add(new MaterialProductTextureData
            {
                OffsetInBlock = 24,
                Texture = new AssetId(0x1111222233334444ul, 0x5555666677778888ul),
                ParameterId = new AssetId(0xAAAAul, 0xBBBBul),
                Name = "Albedo",
                AddressOverride = 1, // Wrap(per-sample override。0=Inherit)
                Kind = 0,            // Color(読み込み中・欠落の既定テクスチャを決める欄の役割)
                AddressOverrideV = 2, // V だけ Clamp(0 = U と同じ)
                FilterOverride = 2,   // Nearest
            });
            writer.Textures.Add(new MaterialProductTextureData
            {
                OffsetInBlock = 28,
                Texture = new AssetId(1, 2),
                ParameterId = new AssetId(0xCCCCul, 0xDDDDul),
                Name = "Normal",
                AddressOverride = 3, // Mirror
                Kind = 2,            // Normal
            });
            // パラメータ表({ guid, name, offset, components })。同一性は ParameterId、Name は副索引。
            writer.Parameters.Add(new MaterialProductParameterData
            {
                ParameterId = new AssetId(0x0102030405060708ul, 0x090A0B0C0D0E0F10ul),
                Name = "Roughness",
                OffsetInBlock = 0,
                ComponentCount = 1,
            });
            writer.Parameters.Add(new MaterialProductParameterData
            {
                ParameterId = new AssetId(0x1112131415161718ul, 0x191A1B1C1D1E1F20ul),
                Name = "Tint",
                OffsetInBlock = 4,
                ComponentCount = 3,
            });

            // レイトレースの所在([0] ベースカラー = Albedo.rgb × Tint.rgb × 0.5 / [1] マスク = Albedo.a / [2] しきい値 = 無し)。
            writer.RtSources.Add(new MaterialProductRtSourceData
            {
                Status = 1,
                TextureIndex = 0,
                FactorParameterId = new AssetId(0x1112131415161718ul, 0x191A1B1C1D1E1F20ul),
                FactorComponent = 0,
                FactorComponentCount = 3,
                ConstantScale = new ZenEditor.Mathematics.Vector3(0.5f, 0.5f, 0.5f),
            });
            writer.RtSources.Add(new MaterialProductRtSourceData
            {
                Status = 1,
                TextureIndex = 0,
                TextureChannel = 3,
                ConstantScale = new ZenEditor.Mathematics.Vector3(1.0f, 1.0f, 1.0f),
            });
            writer.RtSources.Add(new MaterialProductRtSourceData
            {
                Status = 0,
                TextureIndex = 0xFF,
                ConstantScale = new ZenEditor.Mathematics.Vector3(1.0f, 1.0f, 1.0f),
            });

            string actual = Convert.ToHexString(writer.Build());
            // レイアウト変更時の golden 更新用: 実出力を temp へ落とす(C++ 側 MaterialProductBlobTest.cpp の
            // kGoldenHex と本ファイルの GoldenHex を**同時に**この値へ置き換える)。
            try
            {
                System.IO.File.WriteAllText(
                    System.IO.Path.Combine(System.IO.Path.GetTempPath(), "ZenMaterialProductGolden.actual.hex"), actual);
            }
            catch (System.IO.IOException) { }
            Assert.True(GoldenHex == actual, "golden と違う。新しいバイト列(C# と C++ の fixture を同時に更新): " + actual);
        }

        /// <summary>
        /// マテリアルインスタンスの product(Docs/Design/MaterialInstance.md: 根の Guid + 上書きだけ)の golden。同じバイト列を
        /// C++ 側 EngineTests/DynamicMaterialInstanceTest.cpp(kInstanceGoldenHex)が読み、上の golden(根)へ結び付ける。
        /// 上書き: Roughness = 0.9 / Tint を (0, 1, 0) / Albedo を別テクスチャ / Normal を明示的に解除 / 根に無い ID(飛ばされる)。
        /// </summary>
        [Fact]
        public void GeneratedWriter_InstanceMatchesGoldenBytes()
        {
            var writer = new MaterialProductWriter
            {
                InstanceRoot = new AssetId(0xD1, 0x7),
            };
            writer.ValueOverrides.Add(new MaterialProductValueOverrideData
            {
                ParameterId = new AssetId(0x0102030405060708ul, 0x090A0B0C0D0E0F10ul), // Roughness
                ComponentCount = 1,
                X = 0.9f,
            });
            writer.ValueOverrides.Add(new MaterialProductValueOverrideData
            {
                ParameterId = new AssetId(0x1112131415161718ul, 0x191A1B1C1D1E1F20ul), // Tint
                ComponentCount = 3,
                X = 0.0f,
                Y = 1.0f,
                Z = 0.0f,
            });
            writer.ValueOverrides.Add(new MaterialProductValueOverrideData
            {
                ParameterId = new AssetId(0xDEADul, 0xBEEFul), // 根に無い = 飛ばされる
                ComponentCount = 1,
                X = 7.0f,
            });
            writer.TextureOverrides.Add(new MaterialProductTextureOverrideData
            {
                ParameterId = new AssetId(0xAAAAul, 0xBBBBul), // Albedo → 別テクスチャ
                Texture = new AssetId(0x77ul, 0x88ul),
            });
            writer.TextureOverrides.Add(new MaterialProductTextureOverrideData
            {
                ParameterId = new AssetId(0xCCCCul, 0xDDDDul), // Normal → 明示的な解除
                Texture = default,
            });

            string actual = Convert.ToHexString(writer.Build());
            try
            {
                System.IO.File.WriteAllText(
                    System.IO.Path.Combine(System.IO.Path.GetTempPath(), "ZenMaterialInstanceProductGolden.actual.hex"), actual);
            }
            catch (System.IO.IOException) { }
            Assert.True(InstanceGoldenHex == actual, "golden と違う。新しいバイト列(C# と C++ の fixture を同時に更新): " + actual);
        }

        private const string InstanceGoldenHex =
            "505A52422237E4939800000060010000A800000000000000000000000000000000000000A800000000000000A800000000000000000000000000000000000000000000000000000000000000000000000000000000000000A800000000000000A800000000000000D1000000000000000700000000000000A800000003000000200100000200000000000000000000000000000000000000000000000000000000000000000000000807060504030201100F0E0D0C0B0A09010000006666663F000000000000000000000000000000001817161514131211201F1E1D1C1B1A1903000000000000000000803F000000000000000000000000ADDE000000000000EFBE000000000000010000000000E04000000000000000000000000000000000AAAA000000000000BBBB00000000000077000000000000008800000000000000CCCC000000000000DDDD00000000000000000000000000000000000000000000";
    }
}
