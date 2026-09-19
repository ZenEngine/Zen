using System;
using System.Collections.Generic;
using Xunit;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Serialization;

namespace ZenEditor.Tests
{
    /// <summary>
    /// 参照の付け替え(<see cref="AssetReferenceRewriter"/>): AssetRef だけを差し替え、他のフィールドは
    /// バイト一致で保たれ、書き換え後の payload は通常どおりデシリアライズできること。
    /// </summary>
    public sealed class AssetReferenceRewriterTests
    {
        private sealed class MaterialLike
        {
            [ZnProperty] public AssetId Direct { get; set; }
            [ZnProperty] public HardAssetId<Texture2DAsset> Typed { get; set; }
            [ZnProperty] public List<AssetId> Many { get; set; } = new();
            [ZnProperty] public string Name { get; set; } = string.Empty;
            [ZnProperty] public float Roughness { get; set; }
            [ZnProperty] public Nested? Node { get; set; }
        }

        private sealed class Nested
        {
            [ZnProperty] public HardAssetId<Texture2DAsset> Texture { get; set; }
            [ZnProperty] public int EditorX { get; set; }
        }

        private sealed class RecordLike
        {
            [ZnProperty] public string TypeName { get; set; } = string.Empty;
            [ZnProperty] public byte[] Fields { get; set; } = Array.Empty<byte>();
        }

        private sealed class FieldsLike
        {
            [ZnProperty] public AssetId Mesh { get; set; }
        }

        private static readonly FieldTaggedSerializer Serializer = new();

        [Fact]
        public void Rewrite_ReplacesDirectTypedListAndNestedReferences_AndRoundTrips()
        {
            AssetId old = AssetId.New();
            AssetId keep = AssetId.New();
            AssetId replacement = AssetId.New();
            var asset = new MaterialLike
            {
                Direct = old,
                Typed = new HardAssetId<Texture2DAsset>(old),
                Many = { keep, old },
                Name = "M_Test",
                Roughness = 0.25f,
                Node = new Nested { Texture = new HardAssetId<Texture2DAsset>(old), EditorX = 160 },
            };
            byte[] payload = Serializer.SerializeRuntime(asset);

            byte[]? rewritten = AssetReferenceRewriter.Rewrite(
                payload, new Dictionary<AssetId, AssetId> { [old] = replacement }, out int replaced);

            Assert.NotNull(rewritten);
            Assert.Equal(4, replaced);
            Assert.Equal(payload.Length, rewritten!.Length); // 参照は固定長 16B なのでサイズ不変

            HashSet<AssetId> refs = AssetReferenceScanner.ScanPayload(rewritten);
            Assert.DoesNotContain(old, refs);
            Assert.Contains(replacement, refs);
            Assert.Contains(keep, refs);

            var back = Serializer.Deserialize<MaterialLike>(rewritten);
            Assert.Equal(replacement, back.Direct);
            Assert.Equal(replacement, back.Typed.Value);
            Assert.Equal(new[] { keep, replacement }, back.Many);
            Assert.Equal("M_Test", back.Name);
            Assert.Equal(0.25f, back.Roughness);
            Assert.Equal(replacement, back.Node!.Texture.Value);
            Assert.Equal(160, back.Node.EditorX);
        }

        [Fact]
        public void Rewrite_ReplacesInsideNestedDocumentBytes()
        {
            AssetId old = AssetId.New();
            AssetId replacement = AssetId.New();
            var record = new RecordLike
            {
                TypeName = "MeshComponent",
                Fields = Serializer.SerializeRuntime(new FieldsLike { Mesh = old }),
            };
            byte[] payload = Serializer.SerializeRuntime(record);

            byte[]? rewritten = AssetReferenceRewriter.Rewrite(
                payload, new Dictionary<AssetId, AssetId> { [old] = replacement }, out int replaced);

            Assert.NotNull(rewritten);
            Assert.Equal(1, replaced);
            var back = Serializer.Deserialize<RecordLike>(rewritten!);
            Assert.Equal("MeshComponent", back.TypeName);
            Assert.Equal(replacement, Serializer.Deserialize<FieldsLike>(back.Fields).Mesh);
        }

        [Fact]
        public void Rewrite_ReturnsNullWhenNothingMatches()
        {
            byte[] payload = Serializer.SerializeRuntime(new MaterialLike { Direct = AssetId.New(), Name = "x" });
            Assert.Null(AssetReferenceRewriter.Rewrite(
                payload, new Dictionary<AssetId, AssetId> { [AssetId.New()] = AssetId.New() }, out int replaced));
            Assert.Equal(0, replaced);
        }

        [Fact]
        public void Rewrite_IgnoresNonTaggedPayload()
        {
            byte[] raw = { 1, 2, 3, 4, 5, 6, 7, 8 };
            Assert.Null(AssetReferenceRewriter.Rewrite(
                raw, new Dictionary<AssetId, AssetId> { [AssetId.New()] = AssetId.New() }, out _));
        }
    }
}
