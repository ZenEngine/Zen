using System;
using System.Collections.Generic;
using Xunit;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Serialization;

namespace ZenEditor.Tests
{
    /// <summary>
    /// AssetSystemV2 N1: ZTFS wire 形式の golden fixture(言語境界の交換契約)。
    ///
    /// 同一バイト列を C++ 側テスト(AssetTests/FieldTaggedReaderTest.cpp)が ParseFieldTagged で読む。
    /// このテストが割れたら wire 形式が変わったということ — C++ 側 fixture と
    /// FieldTaggedReader を**同時に**更新し、version を上げること(片側だけの変更は契約違反)。
    /// </summary>
    public sealed class FieldTaggedGoldenTests
    {
        // C++ 側と同一の定数(FieldTaggedReaderTest.cpp の kGoldenHex と一致させる)。
        private const string GoldenHex =
            "5A544653010001010101020202F501030302C8030404040000C03F05050800000000000002C00606067A656EE29AA107" +
            "0910887766554433221100FFEEDDCCBBAA9908080A030201020201030201060907040102010E0A0902DEAD";

        private sealed class GoldenFixture
        {
            [ZField(1)] public bool Flag { get; set; }
            [ZField(2)] public int Signed { get; set; }
            [ZField(3)] public uint Unsigned { get; set; }
            [ZField(4)] public float F { get; set; }
            [ZField(5)] public double D { get; set; }
            [ZField(6)] public string Text { get; set; } = string.Empty;
            [ZField(7)] public AssetId Ref { get; set; }
            [ZField(8)] public List<int> Numbers { get; set; } = new();
            [ZField(9)] public Nested? Node { get; set; }
            [ZField(10)] public byte[] Blob { get; set; } = Array.Empty<byte>();
        }

        private sealed class Nested
        {
            [ZField(1)] public int X { get; set; }
        }

        private static GoldenFixture MakeFixture() => new()
        {
            Flag = true,
            Signed = -123,
            Unsigned = 456u,
            F = 1.5f,
            D = -2.25,
            Text = "zen⚡", // UTF-8 マルチバイトを含める
            Ref = new AssetId(0x1122334455667788ul, 0x99AABBCCDDEEFF00ul),
            Numbers = { 1, -2, 3 },
            Node = new Nested { X = 7 },
            Blob = new byte[] { 0xDE, 0xAD },
        };

        [Fact]
        public void Serialize_MatchesGoldenBytes()
        {
            byte[] bytes = new FieldTaggedSerializer().Serialize(MakeFixture(),
                options: new FieldTaggedSerializerOptions { OmitDefaultValues = false });
            Assert.Equal(GoldenHex, Convert.ToHexString(bytes));
        }

        [Fact]
        public void Deserialize_GoldenBytes_Roundtrips()
        {
            var loaded = new FieldTaggedSerializer().Deserialize<GoldenFixture>(Convert.FromHexString(GoldenHex));
            Assert.True(loaded.Flag);
            Assert.Equal(-123, loaded.Signed);
            Assert.Equal(456u, loaded.Unsigned);
            Assert.Equal(1.5f, loaded.F);
            Assert.Equal(-2.25, loaded.D);
            Assert.Equal("zen⚡", loaded.Text);
            Assert.Equal(new AssetId(0x1122334455667788ul, 0x99AABBCCDDEEFF00ul), loaded.Ref);
            Assert.Equal(new List<int> { 1, -2, 3 }, loaded.Numbers);
            Assert.Equal(7, loaded.Node!.X);
            Assert.Equal(new byte[] { 0xDE, 0xAD }, loaded.Blob);
        }
    }
}
