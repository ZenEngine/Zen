using System;
using System.Collections.Generic;
using Xunit;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Serialization;

namespace ZenEditor.Tests
{
    /// <summary>
    /// ZTFS v2 payload の参照走査。参照は wire 種別 AssetRef で型として区別されるため、
    /// ヒューリスティクス(16B Bytes / Guid 文字列)由来の誤検出クラスが存在しないことも固定する。
    /// </summary>
    public sealed class FieldTaggedScanAndSniffTests
    {
        private sealed class MaterialLike
        {
            [ZnProperty] public AssetId Direct { get; set; }                       // AssetRef
            [ZnProperty] public List<AssetId> Many { get; set; } = new();          // 配列内 AssetRef
            [ZnProperty] public HardAssetId<TextureLikeAsset> Typed { get; set; }      // 型付き参照も AssetRef
            [ZnProperty] public NodeLike? Node { get; set; }                       // 入れ子 struct
            [ZnProperty] public byte[] Fields { get; set; } = Array.Empty<byte>(); // 入れ子 ZTFS ブロブ
            [ZnProperty] public string GuidText { get; set; } = string.Empty;      // Guid 形式でも文字列は参照でない
            [ZnProperty] public byte[] Opaque { get; set; } = Array.Empty<byte>(); // 16B でも Bytes は参照でない
        }

        private sealed class TextureLikeAsset : Asset
        {
        }

        private sealed class NodeLike
        {
            [ZnProperty] public AssetId Texture { get; set; }
            [ZnProperty] public int EditorX { get; set; }
        }

        private sealed class ComponentLike
        {
            [ZnProperty] public AssetId Mesh { get; set; }
        }

        [Fact]
        public void ScanPayload_FindsAssetRefsOnly_NoHeuristics()
        {
            AssetId direct = AssetId.New();
            AssetId inList = AssetId.New();
            AssetId typed = AssetId.New();
            AssetId nested = AssetId.New();
            AssetId inBlob = AssetId.New();
            AssetId asText = AssetId.New();   // 文字列としてだけ現れる → 検出されない
            AssetId asOpaque = AssetId.New(); // 16B Bytes としてだけ現れる → 検出されない

            var opaque = new byte[16];
            BitConverter.TryWriteBytes(opaque.AsSpan(0, 8), asOpaque.Low);
            BitConverter.TryWriteBytes(opaque.AsSpan(8, 8), asOpaque.High);

            byte[] blob = new FieldTaggedSerializer().SerializeRuntime(new ComponentLike { Mesh = inBlob });
            byte[] payload = new FieldTaggedSerializer().SerializeRuntime(new MaterialLike
            {
                Direct = direct,
                Many = { inList },
                Typed = new HardAssetId<TextureLikeAsset>(typed),
                Node = new NodeLike { Texture = nested, EditorX = 5 },
                Fields = blob,
                GuidText = asText.ToString(),
                Opaque = opaque,
            });

            HashSet<AssetId> found = AssetReferenceScanner.ScanPayload(payload);

            Assert.Contains(direct, found);
            Assert.Contains(inList, found);
            Assert.Contains(typed, found);
            Assert.Contains(nested, found);
            Assert.Contains(inBlob, found);      // ZTFS の中の ZTFS ブロブまで再帰
            Assert.DoesNotContain(asText, found);   // 文字列ヒューリスティクスは存在しない
            Assert.DoesNotContain(asOpaque, found); // 16B Bytes ヒューリスティクスは存在しない
            Assert.Equal(5, found.Count);
        }
    }
}
