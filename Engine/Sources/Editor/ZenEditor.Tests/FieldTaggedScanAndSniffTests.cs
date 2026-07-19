using System;
using System.Collections.Generic;
using System.IO;
using Xunit;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Serialization;

namespace ZenEditor.Tests
{
    /// <summary>
    /// AssetSystemV2 N1b: FieldTagged('ZTFS')payload の参照走査(ZTFS の中に入れ子で残る
    /// コンポーネント値 ZTBS blob まで再帰することの検証)。
    /// </summary>
    public sealed class FieldTaggedScanAndSniffTests
    {
        //--- ZTFS 参照走査 -------------------------------------------------------------------

        private sealed class MaterialLike
        {
            [ZField(1)] public AssetId Direct { get; set; }                     // adapter 16B
            [ZField(2)] public List<AssetId> Many { get; set; } = new();        // 配列内 adapter
            [ZField(3)] public string GuidText { get; set; } = string.Empty;    // Guid 文字列(ノードプロパティ形)
            [ZField(4)] public NodeLike? Node { get; set; }                     // 入れ子 struct
            [ZField(5)] public byte[] Fields { get; set; } = Array.Empty<byte>(); // 入れ子 ZTBS ブロブ
            [ZField(6)] public string PlainText { get; set; } = string.Empty;   // 非参照(誤検出しない)
        }

        private sealed class NodeLike
        {
            [ZField(1)] public AssetId Texture { get; set; }
            [ZField(2)] public int EditorX { get; set; }
        }

        // ZTBS ブロブ側(ComponentRecord.Fields 相当)。旧 serializer で書く。
        private sealed class LegacyComponentLike
        {
            public AssetId Mesh { get; set; }
        }

        [Fact]
        public void ScanPayload_FieldTagged_FindsAllReferenceForms()
        {
            AssetId direct = AssetId.New();
            AssetId inList = AssetId.New();
            AssetId asText = AssetId.New();
            AssetId nested = AssetId.New();
            AssetId inBlob = AssetId.New();

            byte[] blob = new TaggedBinarySerializer().SerializeRuntime(new LegacyComponentLike { Mesh = inBlob });
            byte[] payload = new FieldTaggedSerializer().SerializeRuntime(new MaterialLike
            {
                Direct = direct,
                Many = { inList },
                GuidText = asText.ToString(),
                Node = new NodeLike { Texture = nested, EditorX = 5 },
                Fields = blob,
                PlainText = "not a reference",
            });

            HashSet<AssetId> found = AssetReferenceScanner.ScanPayload(payload);

            Assert.Contains(direct, found);
            Assert.Contains(inList, found);
            Assert.Contains(asText, found);
            Assert.Contains(nested, found);
            Assert.Contains(inBlob, found); // ZTFS の中の ZTBS ブロブまで再帰
            Assert.Equal(5, found.Count);   // PlainText 等からの誤検出なし
        }
    }
}
