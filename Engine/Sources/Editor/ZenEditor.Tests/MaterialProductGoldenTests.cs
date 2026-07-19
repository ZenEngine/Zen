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
            "505A5242CD4A3B4F1C000000680000002C0000000800000000000000010000000200000038000000020000004341464542414245000000001800000000000000444433332222111188887777666655551C0000000000000001000000000000000200000000000000";

        [Fact]
        public void GeneratedWriter_MatchesGoldenBytes()
        {
            var writer = new MaterialProductWriter
            {
                SourceHash = "CAFEBABE",
                ParamBlockChunk = 0,
                PixelShaderChunk = 1,
                ResolveShaderChunk = 2,
            };
            writer.Textures.Add(new MaterialProductTextureData
            {
                OffsetInBlock = 24,
                Texture = new ZProductGuid(0x1111222233334444ul, 0x5555666677778888ul),
            });
            writer.Textures.Add(new MaterialProductTextureData
            {
                OffsetInBlock = 28,
                Texture = new ZProductGuid(1, 2),
            });

            Assert.Equal(GoldenHex, Convert.ToHexString(writer.Build()));
        }
    }
}
