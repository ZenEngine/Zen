using System;
using Xunit;
using ZenEditor.Generated.Cpp;

namespace ZenEditor.Tests
{
    /// <summary>
    /// AssetSystemV2 N5: MaterialProduct blob の golden fixture(言語境界の交換契約)。
    /// 同一バイト列を C++ 側テスト(EngineTests/MaterialProductBlobTest.cpp)が ProductBlobView で読む。
    /// writer は schema.json(HeaderTool の layout 計算)から生成されるため、C++ 宣言を変えると
    /// ProductVersion ごとバイト列が変わる — その時は両側 fixture を同時更新する。
    /// </summary>
    public sealed class MaterialProductGoldenTests
    {
        private const string GoldenHex =
            "505A5242E79AE362400000002501000050000000080000000000000001000000020000005800000002000000D800000002000000010000000000803E03000000040000000500000006000000070000004341464542414245180000000000000044443333222211118888777766665555AAAA000000000000BBBB000000000000C80000000600000001000000000000001C0000000000000001000000000000000200000000000000CCCC000000000000DDDD000000000000CE000000060000000300000000000000416C6265646F4E6F726D616C000000000807060504030201100F0E0D0C0B0A09180100000900000000000000010000001817161514131211201F1E1D1C1B1A1921010000040000000400000003000000526F7567686E65737354696E74";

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
            });
            writer.Textures.Add(new MaterialProductTextureData
            {
                OffsetInBlock = 28,
                Texture = new AssetId(1, 2),
                ParameterId = new AssetId(0xCCCCul, 0xDDDDul),
                Name = "Normal",
                AddressOverride = 3, // Mirror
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

            Assert.Equal(GoldenHex, Convert.ToHexString(writer.Build()));
        }
    }
}
