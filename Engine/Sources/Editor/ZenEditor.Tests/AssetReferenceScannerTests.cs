using System;
using System.Collections.Generic;
using System.IO;
using System.Text;
using Xunit;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Serialization;

namespace ZenEditor.Tests
{
    public sealed class AssetReferenceScannerTests
    {
        // TaggedBinarySerializer が実際に書く形(AssetId=Object{Low,High}、AssetId<T>=Object{Value:…})を検証する。
        private sealed class FakeMaterialLike
        {
            public AssetId Direct { get; set; }
            public AssetId<Texture2DAsset> Typed { get; set; }
            public List<AssetId> Many { get; set; } = new();
            public string Name { get; set; } = string.Empty;
            public NestedNode? Node { get; set; }
        }

        private sealed class NestedNode
        {
            public AssetId<Texture2DAsset> Texture { get; set; }
            public int EditorX { get; set; }
        }

        // ComponentRecord 相当: 入れ子 ZTBS ドキュメントを byte[] として持つ。
        private sealed class FakeComponentRecordLike
        {
            public string TypeName { get; set; } = string.Empty;
            public byte[] Fields { get; set; } = Array.Empty<byte>();
        }

        private static readonly TaggedBinarySerializer Serializer = new();

        [Fact]
        public void ScanPayload_FindsDirectTypedAndListReferences()
        {
            AssetId direct = AssetId.New();
            AssetId typed = AssetId.New();
            AssetId inList = AssetId.New();
            AssetId nested = AssetId.New();
            var asset = new FakeMaterialLike
            {
                Direct = direct,
                Typed = new AssetId<Texture2DAsset>(typed),
                Many = { inList },
                Name = "M_Test",
                Node = new NestedNode { Texture = new AssetId<Texture2DAsset>(nested), EditorX = 160 },
            };

            HashSet<AssetId> found = AssetReferenceScanner.ScanPayload(Serializer.SerializeRuntime(asset));

            Assert.Contains(direct, found);
            Assert.Contains(typed, found);
            Assert.Contains(inList, found);
            Assert.Contains(nested, found);
            Assert.Equal(4, found.Count); // 文字列/座標などを参照として誤検出しない
        }

        private sealed class FakeNodeRecordLike
        {
            public string TypeName { get; set; } = string.Empty;
            public List<string> Properties { get; set; } = new(); // MaterialNodeRecord 風の "値は文字列" バッグ
        }

        // MaterialGraphDocument 経路: 参照は標準 Guid 文字列として保存される。
        [Fact]
        public void ScanPayload_FindsGuidStringReferences()
        {
            AssetId textureRef = AssetId.New();
            var record = new FakeNodeRecordLike
            {
                TypeName = "TextureSampleNode",
                Properties = { "Roughness", textureRef.ToString(), "0.5" },
            };

            HashSet<AssetId> found = AssetReferenceScanner.ScanPayload(Serializer.SerializeRuntime(record));

            Assert.Contains(textureRef, found);
            Assert.Single(found); // 通常の文字列/数値文字列は拾わない
        }

        [Fact]
        public void ScanPayload_EmptyReferences_YieldNothing()
        {
            var asset = new FakeMaterialLike { Name = "NoRefs" }; // AssetId は全て default(=省略される)
            HashSet<AssetId> found = AssetReferenceScanner.ScanPayload(Serializer.SerializeRuntime(asset));
            Assert.Empty(found);
        }

        // LevelAsset の ComponentRecord.Fields 経路: byte[](UInt 配列として直列化される)の中身が
        // ZTBS ドキュメントなら再帰スキャンされ、コンポーネント内の ResourceRef({low,high})が見つかる。
        [Fact]
        public void ScanPayload_FindsReferences_InsideNestedComponentFieldsDocument()
        {
            AssetId meshRef = AssetId.New();
            var record = new FakeComponentRecordLike
            {
                TypeName = "StaticMeshComponent",
                Fields = BuildCodecStyleDocument("_mesh", meshRef),
            };

            HashSet<AssetId> found = AssetReferenceScanner.ScanPayload(Serializer.SerializeRuntime(record));

            Assert.Contains(meshRef, found);
            Assert.Single(found);
        }

        [Fact]
        public void ScanPayload_InvalidOrTruncatedData_ReturnsEmpty()
        {
            Assert.Empty(AssetReferenceScanner.ScanPayload(Array.Empty<byte>()));
            Assert.Empty(AssetReferenceScanner.ScanPayload(new byte[] { 1, 2, 3 }));

            byte[] valid = Serializer.SerializeRuntime(new FakeMaterialLike { Direct = AssetId.New() });
            Assert.Empty(AssetReferenceScanner.ScanPayload(valid.AsSpan(0, valid.Length / 2).ToArray()));
        }

        /// <summary>
        /// StructValueTaggedCodec が書く形式(ResourceRef = Object{low: UInt, high: UInt}、小文字)を
        /// 手組みで再現する(codec 本体は ZnClass スキーマが要るため)。ビット規約は ZTBS v2。
        /// </summary>
        private static byte[] BuildCodecStyleDocument(string fieldName, AssetId id)
        {
            using var body = new MemoryStream();
            using (var w = new BinaryWriter(body, Encoding.UTF8, leaveOpen: true))
            {
                w.Write7BitEncodedInt(1);      // fieldCount
                w.Write7BitEncodedInt(0);      // nameIdx: fieldName
                byte[] refValue = BuildResourceRef(id);
                w.Write7BitEncodedInt(refValue.Length);
                w.Write(refValue);
            }

            using var stream = new MemoryStream();
            using var writer = new BinaryWriter(stream, Encoding.UTF8);
            writer.Write(0x5342545Au); // 'ZTBS'
            writer.Write((ushort)2);
            writer.Write7BitEncodedInt(3); // 名前テーブル: [fieldName, low, high]
            writer.Write(fieldName);
            writer.Write("low");
            writer.Write("high");
            writer.Write(body.ToArray());
            return stream.ToArray();
        }

        private static byte[] BuildResourceRef(AssetId id)
        {
            using var ms = new MemoryStream();
            using (var w = new BinaryWriter(ms, Encoding.UTF8, leaveOpen: true))
            {
                w.Write((byte)8);          // Kind.Object
                w.Write7BitEncodedInt(2);  // 2 フィールド
                WriteUIntField(w, nameIndex: 1, id.Low);   // low
                WriteUIntField(w, nameIndex: 2, id.High);  // high
            }
            return ms.ToArray();
        }

        private static void WriteUIntField(BinaryWriter w, int nameIndex, ulong value)
        {
            using var ms = new MemoryStream();
            using (var inner = new BinaryWriter(ms, Encoding.UTF8, leaveOpen: true))
            {
                inner.Write((byte)3); // Kind.UInt
                inner.Write7BitEncodedInt64(unchecked((long)value));
            }
            byte[] bytes = ms.ToArray();
            w.Write7BitEncodedInt(nameIndex);
            w.Write7BitEncodedInt(bytes.Length);
            w.Write(bytes);
        }
    }
}
