using System;
using Xunit;
using ZenEditor.Core.Assets;

namespace ZenEditor.Tests
{
    /// <summary>
    /// AssetSystemV2 N2: ZNAS v2 envelope の golden fixture(言語境界の交換契約)。
    ///
    /// 同一バイト列を C++ 側テスト(AssetTests/AssetFileV2GoldenTest.cpp)が ReadAssetFileHeader で読む。
    /// envelope は設計上、二重実装を許す唯一の場所(小さい・低頻度変更)— その代償がこの fixture。
    /// 割れたら wire 形式が変わったということ。C++ 側 fixture と両実装を**同時に**更新すること。
    /// </summary>
    public sealed class AssetFileGoldenTests
    {
        // C++ 側と同一の定数(AssetFileV2GoldenTest.cpp の kGoldenHex と一致させる)。369B。
        internal const string GoldenHex =
            "5A4E4153020000000200000010010000887766554433221100FFEEDDCCBBAA99AB000000070000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000005000000000000000700000000000000100100000000000030000000000000003000000000000000080000000000000040010000000000002000000000000000200000000000000009000000000000006001000000000000060000000000000006000000000000000A0000000000000066010000000000000800000000000000080000000000000005000000000000006E010000000000000300000000000000030000000000000001000000000000000200000000000000770000000000000003000000000000000400000000000000000000000100000000000000AB0000000000000000000000000000000000000003000000000000005A5446530100C500000009000000AABBCC";

        private static AssetFileHeader MakeHeader()
        {
            var header = new AssetFileHeader
            {
                AssetId = new AssetId(0x1122334455667788ul, 0x99AABBCCDDEEFF00ul),
                AssetTypeId = new AssetTypeId(0xAB),
                SchemaVersion = 7,
                IsProduct = true,
                RegistryMeta = new byte[] { 0x5A, 0x54, 0x46, 0x53, 0x01, 0x00 }, // 空 ZTFS
            };
            header.Imports.Add(new AssetImport(new AssetId(1, 2), new AssetTypeId(0x77), AssetRefKind.Hard));
            header.Imports.Add(new AssetImport(new AssetId(3, 4), AssetRefKind.Soft));
            header.Exports.Add(new AssetExport(0, new AssetTypeId(0xAB), 0, 0, 0, 3));
            header.CustomVersions.Add(new AssetCustomVersion(0xC5, 9));
            return header;
        }

        [Fact]
        public void Write_MatchesGoldenBytes()
        {
            byte[] bytes = AssetFile.ToBytes(MakeHeader(), new byte[] { 0xAA, 0xBB, 0xCC });
            Assert.Equal(GoldenHex, Convert.ToHexString(bytes));
        }
    }
}
