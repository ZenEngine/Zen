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
            "5A544653020004426C6F620902DEAD0144050800000000000002C0014604040000C03F04466C6167010101044E6F64650705015802010E074E756D62657273080A03020102020103020106035265660A10887766554433221100FFEEDDCCBBAA99065369676E65640202F501045465787406067A656EE29AA108556E7369676E65640302C803";

        private sealed class GoldenFixture
        {
            [ZnProperty] public bool Flag { get; set; }
            [ZnProperty] public int Signed { get; set; }
            [ZnProperty] public uint Unsigned { get; set; }
            [ZnProperty] public float F { get; set; }
            [ZnProperty] public double D { get; set; }
            [ZnProperty] public string Text { get; set; } = string.Empty;
            [ZnProperty] public AssetId Ref { get; set; }
            [ZnProperty] public List<int> Numbers { get; set; } = new();
            [ZnProperty] public Nested? Node { get; set; }
            [ZnProperty] public byte[] Blob { get; set; } = Array.Empty<byte>();
        }

        private sealed class Nested
        {
            [ZnProperty] public int X { get; set; }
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
            string actual = Convert.ToHexString(bytes);
            if (actual != GoldenHex)
            {
                // 再生成の手掛かり(wire を意図的に変えたときはここから C#/C++ 両 fixture を同時更新)。
                System.IO.File.WriteAllText(
                    System.IO.Path.Combine(System.IO.Path.GetTempPath(), "ztfs_golden_actual.txt"), actual);
            }
            Assert.Equal(GoldenHex, actual);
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
