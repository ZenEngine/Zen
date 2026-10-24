using System;
using System.Collections.Generic;
using Xunit;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Serialization;

namespace ZenEditor.Tests
{
    /// <summary>
    /// ZTFS v2 の参照走査: 参照は wire 種別 AssetRef のみ(FieldTaggedSerializer / StructValueTaggedCodec
    /// 共通のビット契約)。文字列や不透明バイト列を参照として拾うヒューリスティクスは存在しない。
    /// </summary>
    public sealed class AssetReferenceScannerTests
    {
        private sealed class FakeMaterialLike
        {
            [ZnProperty] public AssetId Direct { get; set; }
            [ZnProperty] public HardAssetId<Texture2DAsset> Typed { get; set; }
            [ZnProperty] public List<AssetId> Many { get; set; } = new();
            [ZnProperty] public string Name { get; set; } = string.Empty;
            [ZnProperty] public NestedNode? Node { get; set; }
        }

        private sealed class NestedNode
        {
            [ZnProperty] public HardAssetId<Texture2DAsset> Texture { get; set; }
            [ZnProperty] public int EditorX { get; set; }
        }

        // ComponentRecord 相当: 入れ子 ZTFS ドキュメントを byte[] として持つ。
        private sealed class FakeComponentRecordLike
        {
            [ZnProperty] public string TypeName { get; set; } = string.Empty;
            [ZnProperty] public byte[] Fields { get; set; } = Array.Empty<byte>();
        }

        // 入れ子ドキュメント側(StructValueTaggedCodec が書く形と同じ wire: 参照 = AssetRef)。
        private sealed class FakeComponentFieldsLike
        {
            [ZnProperty] public AssetId Mesh { get; set; }
        }

        private static readonly FieldTaggedSerializer Serializer = new();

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
                Typed = new HardAssetId<Texture2DAsset>(typed),
                Many = { inList },
                Name = "M_Test",
                Node = new NestedNode { Texture = new HardAssetId<Texture2DAsset>(nested), EditorX = 160 },
            };

            HashSet<AssetId> found = AssetReferenceScanner.ScanPayload(Serializer.SerializeRuntime(asset));

            Assert.Contains(direct, found);
            Assert.Contains(typed, found);
            Assert.Contains(inList, found);
            Assert.Contains(nested, found);
            Assert.Equal(4, found.Count); // 文字列/座標などを参照として誤検出しない
        }

        [Fact]
        public void ScanPayload_GuidString_IsNotAReference()
        {
            AssetId asText = AssetId.New();
            var asset = new FakeMaterialLike { Name = asText.ToString() };

            HashSet<AssetId> found = AssetReferenceScanner.ScanPayload(Serializer.SerializeRuntime(asset));

            Assert.Empty(found); // v2 に文字列ヒューリスティクスは無い(参照は型=AssetRef のみ)
        }

        [Fact]
        public void ScanPayload_EmptyReferences_YieldNothing()
        {
            var asset = new FakeMaterialLike { Name = "NoRefs" }; // AssetId は全て default(=省略される)
            HashSet<AssetId> found = AssetReferenceScanner.ScanPayload(Serializer.SerializeRuntime(asset));
            Assert.Empty(found);
        }

        // LevelAsset の ComponentRecord.Fields 経路: byte[] の中身が ZTFS ドキュメントなら再帰スキャンされ、
        // コンポーネント内の ResourceRef(AssetRef)が見つかる。
        [Fact]
        public void ScanPayload_FindsReferences_InsideNestedComponentFieldsDocument()
        {
            AssetId meshRef = AssetId.New();
            var record = new FakeComponentRecordLike
            {
                TypeName = "StaticMeshComponent",
                Fields = Serializer.SerializeRuntime(new FakeComponentFieldsLike { Mesh = meshRef }),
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
    }
}
