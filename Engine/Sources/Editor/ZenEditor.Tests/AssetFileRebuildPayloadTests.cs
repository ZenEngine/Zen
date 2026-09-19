using System;
using System.Collections.Generic;
using System.IO;
using Xunit;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Serialization;

namespace ZenEditor.Tests
{
    /// <summary>
    /// <see cref="AssetFile.RebuildWithHeader(string, AssetFileHeader, byte[])"/>(payload 差し替え版):
    /// 参照の付け替えが使う「payload と ImportMap だけ変え、bulk/サムネはバイト保存」の経路。
    /// </summary>
    public sealed class AssetFileRebuildPayloadTests
    {
        private sealed class RefHolder
        {
            [ZnProperty] public AssetId Mesh { get; set; }
            [ZnProperty] public string Name { get; set; } = string.Empty;
        }

        [Fact]
        public void RebuildWithHeader_KeepsContentHashBulk()
        {
            // CAS(ContentHash)bulk 混在のファイルでもヘッダ差し替えできる(マテリアル再クックの
            // envelope 転写経路。旧実装は NotSupportedException で全マテリアルのロードが壊れていた)。
            string dir = Path.Combine(Path.GetTempPath(), "ZenRebuildCas_" + Guid.NewGuid().ToString("N"));
            string path = Path.Combine(dir, "material.znasset");
            try
            {
                Directory.CreateDirectory(dir);
                var serializer = new FieldTaggedSerializer();
                byte[] payload = serializer.SerializeRuntime(new RefHolder { Mesh = AssetId.New(), Name = "cas" });
                byte[] casBulk = { 1, 2, 3, 4, 5, 6, 7, 8 };
                byte[] inlineBulk = { 9, 8, 7 };
                var header = new AssetFileHeader { AssetId = AssetId.New(), AssetTypeId = new AssetTypeId(1) };
                header.BulkNames.Add("Dxil");
                header.BulkNames.Add("Params");
                File.WriteAllBytes(path, AssetFile.ToBytes(header, payload,
                    new[] { new AssetFile.BulkChunkData(casBulk, ContentAddressed: true),
                            new AssetFile.BulkChunkData(inlineBulk, ContentAddressed: false) }, dir));

                AssetId dependency = AssetId.New();
                Assert.True(AssetFile.TryReadHeader(path, out AssetFileHeader read));
                read.Imports.Add(new AssetImport(dependency, AssetRefKind.Hard)); // ヘッダだけ書き換える(envelope 転写の形)
                File.WriteAllBytes(path, AssetFile.RebuildWithHeader(path, read));

                Assert.True(AssetFile.TryReadHeader(path, out AssetFileHeader after));
                Assert.Equal(dependency, after.Imports[0].Id);
                Assert.Equal(2, after.BulkChunks.Count);
                Assert.Equal(BulkChunkKind.ContentHash, after.BulkChunks[0].Kind);
                Assert.Equal(casBulk, AssetFile.ReadBulkChunk(path, after.BulkChunks[0]));
                Assert.Equal(inlineBulk, AssetFile.ReadBulkChunk(path, after.BulkChunks[1]));
            }
            finally
            {
                if (Directory.Exists(dir)) Directory.Delete(dir, recursive: true);
            }
        }

        [Fact]
        public void RebuildWithHeader_ReplacesPayloadAndKeepsBulkAndThumbnail()
        {
            string path = Path.Combine(Path.GetTempPath(), "ZenRebuild_" + Guid.NewGuid().ToString("N") + ".znasset");
            try
            {
                AssetId old = AssetId.New();
                AssetId replacement = AssetId.New();
                var serializer = new FieldTaggedSerializer();
                byte[] payload = serializer.SerializeRuntime(new RefHolder { Mesh = old, Name = "holder" });
                byte[] bulk = { 9, 8, 7, 6, 5, 4, 3, 2, 1 };
                byte[] thumb = { 0xFF, 0xD8, 0xFF, 0xE0 };
                var header = new AssetFileHeader { AssetId = AssetId.New(), AssetTypeId = new AssetTypeId(1), Thumbnail = thumb };
                header.Imports.Add(new AssetImport(old, AssetRefKind.Hard));
                header.BulkNames.Add("Geometry");
                File.WriteAllBytes(path, AssetFile.ToBytes(header, payload, new[] { bulk }));

                Assert.True(AssetFile.TryReadHeader(path, out AssetFileHeader read));
                byte[]? rewritten = AssetReferenceRewriter.Rewrite(
                    AssetFile.ReadPayload(path, read), new Dictionary<AssetId, AssetId> { [old] = replacement }, out _);
                Assert.NotNull(rewritten);
                read.Imports[0] = read.Imports[0] with { Id = replacement };
                File.WriteAllBytes(path, AssetFile.RebuildWithHeader(path, read, rewritten!));

                Assert.True(AssetFile.TryReadHeader(path, out AssetFileHeader after));
                Assert.Equal(replacement, after.Imports[0].Id);
                Assert.Equal(replacement, serializer.Deserialize<RefHolder>(AssetFile.ReadPayload(path, after)).Mesh);
                Assert.Equal(thumb, AssetFile.ReadThumbnail(path, after));
                Assert.Single(after.BulkChunks);
                Assert.Equal(bulk, AssetFile.ReadBulkChunk(path, after.BulkChunks[0]));
            }
            finally
            {
                if (File.Exists(path)) File.Delete(path);
            }
        }
    }
}
