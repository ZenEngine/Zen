using System;
using System.IO;
using System.Text;
using Xunit;
using ZenEditor.Core.Serialization;

namespace ZenEditor.Tests
{
    /// <summary>
    /// リネーム移行窓([ZnPropertyAlias] / [ZnClassAlias])。
    /// 読み込みだけ旧名を解決し、書き込みは常に現行名(=再保存で移行が完了する)ことを固定する。
    /// </summary>
    public sealed class FieldTaggedAliasTests
    {
        private sealed class Renamed
        {
            [ZnProperty]
            [ZnPropertyAlias("OldSpeed")]
            public float Speed { get; set; }

            [ZnProperty]
            [ZnPropertyAlias("Hp")]
            [ZnPropertyAlias("HitPoints")]
            public int Health { get; set; }
        }

        private static byte[] WriteDocument(params (string Name, ZtfsWire Wire, byte[] Bytes)[] fields) =>
            ZtfsTestData.Document(fields);

        private static byte[] ZigZag(long value) => ZtfsTestData.ZigZag(value);

        [Fact]
        public void OldFieldName_ResolvesViaAlias()
        {
            byte[] payload = WriteDocument(
                ("OldSpeed", ZtfsWire.Fixed32, BitConverter.GetBytes(2.5f)),
                ("HitPoints", ZtfsWire.VarIntSigned, ZigZag(42)));

            var loaded = new FieldTaggedSerializer().Deserialize<Renamed>(payload);
            Assert.Equal(2.5f, loaded.Speed); // alias で解決 = 未知フィールド(破棄)扱いにならない
            Assert.Equal(42, loaded.Health);
        }

        [Fact]
        public void Resave_WritesCurrentNamesOnly()
        {
            byte[] old = WriteDocument(("OldSpeed", ZtfsWire.Fixed32, BitConverter.GetBytes(1.0f)));
            var loaded = new FieldTaggedSerializer().Deserialize<Renamed>(old);
            byte[] resaved = new FieldTaggedSerializer().Serialize(loaded,
                options: new FieldTaggedSerializerOptions { OmitDefaultValues = false });

            string hex = Convert.ToHexString(resaved);
            string oldNameHex = Convert.ToHexString(Encoding.UTF8.GetBytes("OldSpeed"));
            string newNameHex = Convert.ToHexString(Encoding.UTF8.GetBytes("Speed"));
            Assert.DoesNotContain(oldNameHex, hex, StringComparison.Ordinal);
            Assert.Contains(newNameHex, hex, StringComparison.Ordinal);
        }

        // ===== "$type"(schema name)の alias =====

        private abstract class Shape
        {
        }

        [ZnClass("Round")]
        [ZnClassAlias("Circle")]
        private sealed class RoundShape : Shape
        {
            [ZnProperty] public float Radius { get; set; }
        }

        private sealed class ShapeHolder
        {
            [ZnProperty] public Shape? Item { get; set; }
        }

        [Fact]
        public void OldSchemaName_ResolvesViaClassAlias_AndResaveWritesCurrent()
        {
            // 旧 schema name("Circle")の "$type" を持つ旧ファイル相当の document を直接組み立てる。
            using var stream = new MemoryStream();
            using var writer = new BinaryWriter(stream, Encoding.UTF8);
            ZtfsWireFormat.WriteDocumentHeader(writer);
            using var item = new MemoryStream();
            using var itemWriter = new BinaryWriter(item, Encoding.UTF8);
            ZtfsWireFormat.WriteField(itemWriter, "$type", ZtfsWire.String, Encoding.UTF8.GetBytes("Circle"));
            ZtfsWireFormat.WriteField(itemWriter, "Radius", ZtfsWire.Fixed32, BitConverter.GetBytes(3.0f));
            itemWriter.Flush();
            ZtfsWireFormat.WriteField(writer, "Item", ZtfsWire.Struct, item.ToArray());
            writer.Flush();

            var loaded = new FieldTaggedSerializer().Deserialize<ShapeHolder>(stream.ToArray());
            var round = Assert.IsType<RoundShape>(loaded.Item);
            Assert.Equal(3.0f, round.Radius);

            // 再保存は現行 schema name で書く。
            byte[] resaved = new FieldTaggedSerializer().Serialize(loaded,
                options: new FieldTaggedSerializerOptions { OmitDefaultValues = false });
            string resavedHex = Convert.ToHexString(resaved);
            Assert.Contains(Convert.ToHexString(Encoding.UTF8.GetBytes("Round")), resavedHex, StringComparison.Ordinal);
            Assert.DoesNotContain(Convert.ToHexString(Encoding.UTF8.GetBytes("Circle")), resavedHex, StringComparison.Ordinal);
        }

        // ===== 衝突宣言の fail-loud =====

        private sealed class AliasCollidesWithProperty
        {
            [ZnProperty] public int Value { get; set; }

            [ZnProperty]
            [ZnPropertyAlias("Value")] // 現行プロパティ名と衝突
            public int Count { get; set; }
        }

        private sealed class AliasSharedByTwoProperties
        {
            [ZnProperty]
            [ZnPropertyAlias("Old")]
            public int A { get; set; }

            [ZnProperty]
            [ZnPropertyAlias("Old")] // 同じ alias を別プロパティにも
            public int B { get; set; }
        }

        [Fact]
        public void CollidingAliasDeclarations_FailLoud()
        {
            byte[] empty = WriteDocument();
            Assert.Throws<InvalidOperationException>(
                () => new FieldTaggedSerializer().Deserialize<AliasCollidesWithProperty>(empty));
            Assert.Throws<InvalidOperationException>(
                () => new FieldTaggedSerializer().Deserialize<AliasSharedByTwoProperties>(empty));
        }
    }
}
