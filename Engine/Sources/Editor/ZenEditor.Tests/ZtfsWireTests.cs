using System;
using System.IO;
using System.Text;
using Xunit;
using ZenEditor.Core.Serialization;

namespace ZenEditor.Tests
{
    /// <summary>
    /// ZtfsWriter / ZtfsReader(span ベースの読み書き)のビット互換と厳格読み。
    /// 期待値は BinaryWriter(.NET 標準の 7bit 長・LE)で組んだ独立のバイト列 = 旧実装と同じ形。
    /// </summary>
    public sealed class ZtfsWireTests
    {
        /// <summary>BinaryWriter で 1 フィールドを組む(独立した期待値)。</summary>
        private static byte[] ExpectedField(string name, ZtfsWire wire, byte[] value)
        {
            using var stream = new MemoryStream();
            using var writer = new BinaryWriter(stream, Encoding.UTF8);
            byte[] nameBytes = Encoding.UTF8.GetBytes(name);
            writer.Write7BitEncodedInt(nameBytes.Length);
            writer.Write(nameBytes);
            writer.Write((byte)wire);
            writer.Write7BitEncodedInt(value.Length);
            writer.Write(value);
            writer.Flush();
            return stream.ToArray();
        }

        private static byte[] Pattern(int length)
        {
            var bytes = new byte[length];
            for (int i = 0; i < length; i++)
            {
                bytes[i] = (byte)(i * 31 + 7);
            }
            return bytes;
        }

        [Theory]
        [InlineData(0)]
        [InlineData(1)]
        [InlineData(127)]       // 長さ varint 1 バイトの上限
        [InlineData(128)]       // 2 バイト = 値を 1 バイトずらす
        [InlineData(16383)]
        [InlineData(16384)]     // 3 バイト
        [InlineData(300000)]    // バッファの伸長をまたぐ
        public void LengthPrefix_MatchesBinaryWriter(int length)
        {
            byte[] value = Pattern(length);
            using var writer = new ZtfsWriter(16);
            ZtfsWireFormat.FieldScope scope = ZtfsWireFormat.BeginField(writer, "名前");
            writer.WriteBytes(value);
            ZtfsWireFormat.EndField(writer, scope, ZtfsWire.Bytes);

            Assert.Equal(ExpectedField("名前", ZtfsWire.Bytes, value), writer.ToArray());
        }

        [Fact]
        public void NestedLongValues_MatchBinaryWriter()
        {
            // 内側も外側も 128 以上 = 入れ子のずらしが両方で起きる。
            byte[] inner = Pattern(200);
            byte[] innerRecord = ExpectedField("Inner", ZtfsWire.Bytes, inner);
            byte[] expected = ExpectedField("Outer", ZtfsWire.Struct, innerRecord);

            using var writer = new ZtfsWriter(8);
            ZtfsWireFormat.FieldScope outer = ZtfsWireFormat.BeginField(writer, "Outer");
            ZtfsWireFormat.FieldScope innerScope = ZtfsWireFormat.BeginField(writer, "Inner");
            writer.WriteBytes(inner);
            ZtfsWireFormat.EndField(writer, innerScope, ZtfsWire.Bytes);
            ZtfsWireFormat.EndField(writer, outer, ZtfsWire.Struct);

            Assert.Equal(expected, writer.ToArray());
        }

        [Fact]
        public void CancelField_LeavesNoTrace()
        {
            using var writer = new ZtfsWriter();
            ZtfsWireFormat.WriteField(writer, "A", ZtfsWire.Bool, new byte[] { 1 });
            ZtfsWireFormat.FieldScope cancelled = ZtfsWireFormat.BeginField(writer, "B");
            writer.WriteBytes(Pattern(500));
            ZtfsWireFormat.CancelField(writer, cancelled);
            ZtfsWireFormat.WriteField(writer, "C", ZtfsWire.Bool, new byte[] { 0 });

            byte[] expected = [.. ExpectedField("A", ZtfsWire.Bool, [1]), .. ExpectedField("C", ZtfsWire.Bool, [0])];
            Assert.Equal(expected, writer.ToArray());
        }

        [Theory]
        [InlineData(0L)]
        [InlineData(-1L)]
        [InlineData(63L)]
        [InlineData(-64L)]
        [InlineData(long.MaxValue)]
        [InlineData(long.MinValue)]
        public void ZigZag_RoundTrips(long value)
        {
            using var writer = new ZtfsWriter();
            ZtfsWireFormat.WriteZigZag(writer, value);
            var reader = new ZtfsReader(writer.WrittenSpan);
            Assert.Equal(value, ZtfsWireFormat.ReadZigZag(ref reader));
            Assert.True(reader.End);
        }

        [Fact]
        public void ReadField_ReturnsValueSlice()
        {
            byte[] value = Pattern(1000);
            byte[] bytes = [.. ExpectedField("X", ZtfsWire.Bytes, value), .. ExpectedField("Y", ZtfsWire.Bool, [1])];
            var reader = new ZtfsReader(bytes);

            ReadOnlySpan<byte> x = ZtfsWireFormat.ReadField(ref reader, out string nameX, out ZtfsWire wireX);
            Assert.Equal("X", nameX);
            Assert.Equal(ZtfsWire.Bytes, wireX);
            Assert.True(x.SequenceEqual(value));

            ReadOnlySpan<byte> y = ZtfsWireFormat.ReadField(ref reader, out string nameY, out _);
            Assert.Equal("Y", nameY);
            Assert.Equal(1, y[0]);
            Assert.True(reader.End);
        }

        [Fact]
        public void TruncatedInput_IsInvalidData()
        {
            byte[] field = ExpectedField("Name", ZtfsWire.Bytes, Pattern(300));
            for (int cut = 1; cut < field.Length; cut += 37)
            {
                byte[] truncated = field[..cut];
                Assert.Throws<InvalidDataException>(() =>
                {
                    var reader = new ZtfsReader(truncated);
                    ZtfsWireFormat.ReadField(ref reader, out _, out _);
                });
            }
        }

        [Fact]
        public void OverlongVarInt_IsInvalidData()
        {
            // 32bit 長に 6 バイト目が続く(5 バイト目に継続ビット)。
            byte[] bytes = [0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x01];
            Assert.Throws<InvalidDataException>(() =>
            {
                var reader = new ZtfsReader(bytes);
                reader.ReadVarInt32();
            });
        }
    }
}
