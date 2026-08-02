using System;
using System.IO;
using Xunit;
using ZenEditor.Core.Serialization;
using ZenEditor.Mathematics;

namespace ZenEditor.Tests
{
    /// <summary>
    /// first-class 数学型 wire(Float2/Float3/Float4/Color32/Guid)の round-trip と golden fixture。
    /// golden は C++ 側(AssetTests/FieldTaggedReaderTest.cpp の kMathGoldenHex)と同一バイト列。
    /// 旧形式(Wire.Bytes の Guid / adapter 符号化 LinearColor)の互換読みもここで固定する。
    /// </summary>
    public sealed class FieldTaggedMathTypesTests
    {
        private sealed class MathFixture
        {
            [ZnProperty] public Vector2 V2 { get; set; }
            [ZnProperty] public Vector3 V3 { get; set; }
            [ZnProperty] public Vector4 V4 { get; set; }
            [ZnProperty] public Quaternion Rot { get; set; }
            [ZnProperty] public LinearColor Tint { get; set; }
            [ZnProperty] public Color Rgba { get; set; }
            [ZnProperty] public Guid Id { get; set; }
        }

        private static MathFixture MakeFixture() => new()
        {
            V2 = new Vector2(1.0f, -2.0f),
            V3 = new Vector3(0.5f, 1.5f, -3.0f),
            V4 = new Vector4(1.0f, 2.0f, 3.0f, 4.0f),
            Rot = new Quaternion(0.0f, 0.0f, 0.7071068f, 0.7071068f),
            Tint = new LinearColor(1.0f, 0.5f, 0.25f, 1.0f),
            Rgba = new Color(255, 128, 64, 32),
            Id = Guid.Parse("11223344-5566-7788-99aa-bbccddeeff00"),
        };

        // C++ 側と同一の定数(FieldTaggedReaderTest.cpp の kMathGoldenHex と一致させる)。
        private const string GoldenHex =
            "5A54465302000249640F10112233445566778899AABBCCDDEEFF0004526762610E04FF80402003526F740D10000000000"
            + "0000000F404353FF404353F0454696E740D100000803F0000003F0000803E0000803F0256320B080000803F000000C002"
            + "56330C0C0000003F0000C03F000040C00256340D100000803F000000400000404000008040";

        [Fact]
        public void MathTypes_Roundtrip()
        {
            MathFixture source = MakeFixture();
            byte[] bytes = new FieldTaggedSerializer().Serialize(source,
                options: new FieldTaggedSerializerOptions { OmitDefaultValues = false });
            var loaded = new FieldTaggedSerializer().Deserialize<MathFixture>(bytes);

            Assert.Equal(source.V2, loaded.V2);
            Assert.Equal(source.V3, loaded.V3);
            Assert.Equal(source.V4, loaded.V4);
            Assert.Equal(source.Rot, loaded.Rot);
            Assert.Equal(source.Tint, loaded.Tint);
            Assert.Equal(source.Rgba, loaded.Rgba);
            Assert.Equal(source.Id, loaded.Id);
        }

        [Fact]
        public void MathTypes_MatchGoldenBytes()
        {
            byte[] bytes = new FieldTaggedSerializer().Serialize(MakeFixture(),
                options: new FieldTaggedSerializerOptions { OmitDefaultValues = false });
            string actual = Convert.ToHexString(bytes);
            if (actual != GoldenHex)
            {
                File.WriteAllText(Path.Combine(Path.GetTempPath(), "ztfs_math_golden_actual.txt"), actual);
            }
            Assert.Equal(GoldenHex, actual);
        }

        /// <summary>first-class 化以前の旧形式(Wire.Bytes)を読めること(再保存で新タグへ移行する互換窓)。</summary>
        [Fact]
        public void LegacyBytesForms_StillDecode()
        {
            Guid id = Guid.Parse("11223344-5566-7788-99aa-bbccddeeff00");
            var tint = new LinearColor(1.0f, 0.5f, 0.25f, 1.0f);

            using var stream = new MemoryStream();
            using var writer = new BinaryWriter(stream);
            ZtfsWireFormat.WriteDocumentHeader(writer);
            ZtfsWireFormat.WriteField(writer, "Id", ZtfsWire.Bytes, id.ToByteArray(bigEndian: true));
            var tintBytes = new byte[16];
            BitConverter.TryWriteBytes(tintBytes.AsSpan(0, 4), tint.R);
            BitConverter.TryWriteBytes(tintBytes.AsSpan(4, 4), tint.G);
            BitConverter.TryWriteBytes(tintBytes.AsSpan(8, 4), tint.B);
            BitConverter.TryWriteBytes(tintBytes.AsSpan(12, 4), tint.A);
            ZtfsWireFormat.WriteField(writer, "Tint", ZtfsWire.Bytes, tintBytes);
            writer.Flush();

            var loaded = new FieldTaggedSerializer().Deserialize<MathFixture>(stream.ToArray());
            Assert.Equal(id, loaded.Id);
            Assert.Equal(tint, loaded.Tint);
        }

        /// <summary>サイズ不一致・型不一致は fail-loud。</summary>
        [Fact]
        public void WrongSizeOrType_Throws()
        {
            using var stream = new MemoryStream();
            using var writer = new BinaryWriter(stream);
            ZtfsWireFormat.WriteDocumentHeader(writer);
            ZtfsWireFormat.WriteField(writer, "V3", ZtfsWire.Float3, new byte[8]); // 12B のはずが 8B
            writer.Flush();
            Assert.Throws<InvalidDataException>(
                () => new FieldTaggedSerializer().Deserialize<MathFixture>(stream.ToArray()));

            using var stream2 = new MemoryStream();
            using var writer2 = new BinaryWriter(stream2);
            ZtfsWireFormat.WriteDocumentHeader(writer2);
            ZtfsWireFormat.WriteField(writer2, "V2", ZtfsWire.Float3, new byte[12]); // V2 は Vector2(Float2 のみ)
            writer2.Flush();
            Assert.Throws<InvalidDataException>(
                () => new FieldTaggedSerializer().Deserialize<MathFixture>(stream2.ToArray()));
        }
    }
}
