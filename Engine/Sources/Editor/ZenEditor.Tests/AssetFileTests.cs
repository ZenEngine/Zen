using System;
using System.IO;
using System.Linq;
using Xunit;
using ZenEditor.Core.Assets;

namespace ZenEditor.Tests
{
    /// <summary>
    /// アセットファイル形式の write(C#) → header 高速 read(C#)round-trip。
    /// ディスクレイアウトは C++ <c>ZnAsset/AssetFile.h</c> と同一オフセットなので、ここが緑なら
    /// C# writer ↔ reader、ひいては C++ reader との契約も担保される。
    /// </summary>
    public class AssetFileTests : IDisposable
    {
        private readonly string _path;

        public AssetFileTests()
        {
            _path = Path.Combine(Path.GetTempPath(), "ZenAssetFile_" + Guid.NewGuid().ToString("N") + ".znasset");
        }

        private static ContentHash Hash(byte seed)
        {
            byte[] bytes = new byte[ContentHash.Size];
            for (int i = 0; i < bytes.Length; ++i)
            {
                bytes[i] = (byte)(seed + i);
            }
            return new ContentHash(bytes);
        }

        [Fact]
        public void Roundtrip_ScalarsAndImportMap()
        {
            var header = new AssetFileHeader
            {
                AssetId = new AssetId(0x1122334455667788ul, 0x99AABBCCDDEEFF00ul),
                AssetTypeId = 0xDEADBEEF,
                SchemaVersion = 7,
                InputHash = Hash(1),
                PayloadHash = Hash(100),
            };
            header.Imports.Add(new AssetImport(new AssetId(1, 2), 0x77, AssetRefKind.Hard));
            header.Imports.Add(new AssetImport(new AssetId(3, 4), AssetRefKind.EditorOnly));
            header.Imports.Add(new AssetImport(new AssetId(5, 6), AssetRefKind.Soft));

            AssetFile.Save(_path, header, ReadOnlySpan<byte>.Empty);

            Assert.True(AssetFile.TryReadHeader(_path, out AssetFileHeader read));
            Assert.Equal(header.AssetId, read.AssetId);
            Assert.Equal(header.AssetTypeId, read.AssetTypeId);
            Assert.Equal(header.SchemaVersion, read.SchemaVersion);
            Assert.False(read.IsProduct);
            Assert.Equal(header.Imports, read.Imports); // kind/expectedType 込みで一致
        }

        [Fact]
        public void Roundtrip_ExportsRegistryMetaCustomVersions_AndProductFlag()
        {
            var header = new AssetFileHeader
            {
                AssetId = AssetId.New(),
                AssetTypeId = 5,
                SchemaVersion = 0xC0FFEE, // product では ProductVersion スロット
                IsProduct = true,
                RegistryMeta = new byte[] { 0x5A, 0x54, 0x46, 0x53, 1, 0 }, // 空 ZTFS
            };
            header.Exports.Add(new AssetExport(0, 5, 0, 0, 0, 1234));
            header.Exports.Add(new AssetExport(1, 9, 0, 2, 1234, 10));
            header.CustomVersions.Add(new AssetCustomVersion(0xAB, 3));

            AssetFile.Save(_path, header, new byte[] { 1, 2, 3 });

            Assert.True(AssetFile.TryReadHeader(_path, out AssetFileHeader read));
            Assert.True(read.IsProduct);
            Assert.Equal(header.Exports, read.Exports);
            Assert.Equal(header.CustomVersions, read.CustomVersions);
            Assert.Equal(header.RegistryMeta, read.RegistryMeta);
        }

        [Fact]
        public void Roundtrip_BulkChunks_BothKinds()
        {
            var header = new AssetFileHeader { AssetId = AssetId.New() };
            header.BulkChunks.Add(new BulkChunkRef
            {
                Kind = BulkChunkKind.InlineOffset,
                Codec = AssetCodec.None,
                RawSize = 4096,
                Offset = 12345,
                Size = 2048,
            });
            header.BulkChunks.Add(new BulkChunkRef
            {
                Kind = BulkChunkKind.ContentHash,
                Codec = AssetCodec.Oodle,
                RawSize = 8192,
                Hash = Hash(42),
            });

            AssetFile.Save(_path, header, new byte[] { 1, 2, 3, 4 });

            Assert.True(AssetFile.TryReadHeader(_path, out AssetFileHeader read));
            Assert.Equal(2, read.BulkChunks.Count);

            BulkChunkRef inline = read.BulkChunks[0];
            Assert.Equal(BulkChunkKind.InlineOffset, inline.Kind);
            Assert.Equal(4096ul, inline.RawSize);
            Assert.Equal(12345ul, inline.Offset);
            Assert.Equal(2048ul, inline.Size);

            BulkChunkRef cas = read.BulkChunks[1];
            Assert.Equal(BulkChunkKind.ContentHash, cas.Kind);
            Assert.Equal(AssetCodec.Oodle, cas.Codec);
            Assert.Equal(8192ul, cas.RawSize);
        }

        [Fact]
        public void InlineBulk_CanBeReadLazily_FromChunkRef()
        {
            var header = new AssetFileHeader { AssetId = AssetId.New(), AssetTypeId = 12 };
            byte[] payload = { 10, 20, 30, 40, 50 };
            File.WriteAllBytes(_path, AssetFile.ToBytesWithInlineBulk(header, payload));

            Assert.True(AssetFile.TryReadHeader(_path, out AssetFileHeader read));
            BulkChunkRef chunk = Assert.Single(read.BulkChunks);
            Assert.Equal(BulkChunkKind.InlineOffset, chunk.Kind);
            Assert.Equal((ulong)payload.Length, chunk.RawSize);
            Assert.Equal((ulong)payload.Length, chunk.Size);

            byte[] loaded = AssetFile.ReadBulkChunk(_path, chunk);
            Assert.Equal(payload, loaded);
        }

        [Fact]
        public void Roundtrip_EditorMetadata()
        {
            var header = new AssetFileHeader
            {
                AssetId = AssetId.New(),
                EditorMetadata = "{\"Source\":\"C:/art/hero.tga\",\"Importer\":\"Texture\"}",
            };
            AssetFile.Save(_path, header, ReadOnlySpan<byte>.Empty);

            Assert.True(AssetFile.TryReadHeader(_path, out AssetFileHeader read));
            Assert.Equal(header.EditorMetadata, read.EditorMetadata);
        }

        [Fact]
        public void TryReadHeader_DoesNotDependOnPayloadSize()
        {
            var header = new AssetFileHeader { AssetId = AssetId.New(), AssetTypeId = 9 };
            header.Imports.Add(new AssetImport(new AssetId(7, 8), AssetRefKind.Hard));

            // payload が巨大でも header 読みは前方の数百バイトしか触らない。
            byte[] bigPayload = new byte[5 * 1024 * 1024];
            AssetFile.Save(_path, header, bigPayload);

            Assert.True(AssetFile.TryReadHeader(_path, out AssetFileHeader read));
            Assert.Equal(9u, read.AssetTypeId);
            Assert.Equal(new AssetId(7, 8), Assert.Single(read.Imports).Id);
        }

        [Fact]
        public void TryReadHeader_RejectsGarbage()
        {
            File.WriteAllBytes(_path, new byte[] { 0xFF, 0x00, 0xFF, 0x00, 1, 2, 3, 4 });
            Assert.False(AssetFile.TryReadHeader(_path, out _));
        }

        public void Dispose()
        {
            try { File.Delete(_path); } catch { }
        }
    }
}
