using System;
using System.IO;
using System.Text;
using Xunit;
using ZenEditor.Core.Serialization;

namespace ZenEditor.Tests
{
    /// <summary>
    /// デコードの厳格化(束 A): 死んだ寛容の除去(Fixed32⇄Fixed64 の暗黙変換)・
    /// 整数範囲外/型不一致の InvalidDataException 統一・ctor 例外の fail-loud。
    /// </summary>
    public sealed class FieldTaggedStrictDecodeTests
    {
        private sealed class Numbers
        {
            [ZnProperty] public float F { get; set; }
            [ZnProperty] public double D { get; set; }
            [ZnProperty] public int I { get; set; }
            [ZnProperty] public byte B { get; set; }
            [ZnProperty] public string S { get; set; } = string.Empty;
        }

        private static byte[] Document(params (string Name, ZtfsWire Wire, byte[] Bytes)[] fields) =>
            ZtfsTestData.Document(fields);

        private static byte[] ZigZag(long value) => ZtfsTestData.ZigZag(value);

        [Fact]
        public void FixedWidthMismatch_IsCorruption()
        {
            // float プロパティに Fixed64 / double プロパティに Fixed32(writer は絶対に出さない組合せ)。
            byte[] f64ForFloat = Document(("F", ZtfsWire.Fixed64, BitConverter.GetBytes(1.0)));
            Assert.Throws<InvalidDataException>(() => new FieldTaggedSerializer().Deserialize<Numbers>(f64ForFloat));

            byte[] f32ForDouble = Document(("D", ZtfsWire.Fixed32, BitConverter.GetBytes(1.0f)));
            Assert.Throws<InvalidDataException>(() => new FieldTaggedSerializer().Deserialize<Numbers>(f32ForDouble));
        }

        [Fact]
        public void IntegerOutOfRange_IsInvalidData()
        {
            // byte プロパティに 300(OverflowException でなく InvalidDataException に統一)。
            byte[] payload = Document(("B", ZtfsWire.VarIntSigned, ZigZag(300)));
            Assert.Throws<InvalidDataException>(() => new FieldTaggedSerializer().Deserialize<Numbers>(payload));
        }

        [Fact]
        public void IntegerWireForNonIntegerType_IsInvalidData()
        {
            // string プロパティに VarIntSigned(旧: Convert.ChangeType が "5" に化けさせていた)。
            byte[] payload = Document(("S", ZtfsWire.VarIntSigned, ZigZag(5)));
            Assert.Throws<InvalidDataException>(() => new FieldTaggedSerializer().Deserialize<Numbers>(payload));
        }

        [Fact]
        public void IntegerWidening_StillWorks()
        {
            // 正当な拡幅(int 値 → long/int)は従来どおり。
            byte[] payload = Document(("I", ZtfsWire.VarIntSigned, ZigZag(123)));
            var loaded = new FieldTaggedSerializer().Deserialize<Numbers>(payload);
            Assert.Equal(123, loaded.I);
        }

        // ===== ctor 例外の fail-loud =====

        private sealed class ThrowingCtor
        {
            public ThrowingCtor() => throw new InvalidOperationException("ctor bug");

            [ZnProperty] public int X { get; set; }
        }

        private sealed class Holder
        {
            [ZnProperty] public ThrowingCtor? Item { get; set; }
        }

        [Fact]
        public void ThrowingCtor_SurfacesOriginalException()
        {
            byte[] item = Document(("X", ZtfsWire.VarIntSigned, ZigZag(1)));
            // ネスト record の生成で ctor が投げる → 原因を保った InvalidOperationException。
            using var stream = new MemoryStream();
            using var writer = new BinaryWriter(stream, Encoding.UTF8);
            ZtfsWireFormat.WriteDocumentHeader(writer);
            ZtfsWireFormat.WriteField(writer, "Item", ZtfsWire.Struct, item[6..]); // document ヘッダを剥いだ record 部
            writer.Flush();

            var thrown = Assert.Throws<InvalidOperationException>(
                () => new FieldTaggedSerializer().Deserialize<Holder>(stream.ToArray()));
            Assert.Contains("ctor bug", thrown.InnerException?.Message ?? thrown.Message, StringComparison.Ordinal);
        }
    }
}
