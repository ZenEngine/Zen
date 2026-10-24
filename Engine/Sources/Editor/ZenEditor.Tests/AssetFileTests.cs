using System;
using System.Collections.Generic;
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
        public void ContentAddressedBulk_RoundtripsViaCas_AndDeduplicates()
        {
            // CAS チャンク: バイト列はファイルへ連結されず sibling の cas/ へ置かれ、行は ContentHash 参照。
            // 同一バイト列は何個の product から参照されても cas 上 1 ファイル(重複排除)。
            string directory = Path.Combine(Path.GetTempPath(), "ZenCas_" + Guid.NewGuid().ToString("N"));
            Directory.CreateDirectory(directory);
            try
            {
                byte[] inline = { 1, 2, 3, 4 };
                byte[] shared = Enumerable.Range(0, 300).Select(i => (byte)(i * 7)).ToArray();

                var headerA = new AssetFileHeader { AssetId = AssetId.New(), AssetTypeId = new AssetTypeId(1), IsProduct = true };
                string pathA = Path.Combine(directory, "a.znasset");
                File.WriteAllBytes(pathA, AssetFile.ToBytes(headerA, ReadOnlySpan<byte>.Empty,
                    new[] { new AssetFile.BulkChunkData(inline, ContentAddressed: false),
                            new AssetFile.BulkChunkData(shared, ContentAddressed: true) }, directory));

                Assert.True(AssetFile.TryReadHeader(pathA, out AssetFileHeader readA));
                Assert.Equal(BulkChunkKind.InlineOffset, readA.BulkChunks[0].Kind);
                Assert.Equal(BulkChunkKind.ContentHash, readA.BulkChunks[1].Kind);
                Assert.Equal(inline, AssetFile.ReadBulkChunk(pathA, readA.BulkChunks[0]));
                Assert.Equal(shared, AssetFile.ReadBulkChunk(pathA, readA.BulkChunks[1]));
                Assert.True(AssetFile.BulkChunksResolvable(pathA, readA));

                // 2 個目の product が同じバイト列を参照しても cas ファイルは増えない。
                var headerB = new AssetFileHeader { AssetId = AssetId.New(), AssetTypeId = new AssetTypeId(1), IsProduct = true };
                string pathB = Path.Combine(directory, "b.znasset");
                File.WriteAllBytes(pathB, AssetFile.ToBytes(headerB, ReadOnlySpan<byte>.Empty,
                    new[] { new AssetFile.BulkChunkData(shared, ContentAddressed: true) }, directory));
                Assert.True(AssetFile.TryReadHeader(pathB, out AssetFileHeader readB));
                Assert.Equal(shared, AssetFile.ReadBulkChunk(pathB, readB.BulkChunks[0]));
                Assert.Single(Directory.GetFiles(Path.Combine(directory, AssetCas.DirectoryName)));

                // cas を消すと解決不能 = 鮮度判定が stale 側へ倒す(再 cook が write-if-absent で復元する)。
                Directory.Delete(Path.Combine(directory, AssetCas.DirectoryName), recursive: true);
                Assert.False(AssetFile.BulkChunksResolvable(pathA, readA));
                Assert.ThrowsAny<IOException>(() => AssetFile.ReadBulkChunk(pathA, readA.BulkChunks[1]));
            }
            finally
            {
                try { Directory.Delete(directory, recursive: true); } catch { }
            }
        }

        [Fact]
        public void EmptyContentAddressedChunk_NeedsNoBlob()
        {
            // 空の CAS チャンクは blob を持たない(C++ StoreAssetCasChunk / ReadAssetBulkChunk と同じ約束。ページ化メッシュの
            // product は描画の LOD0 行を空の CAS チャンクで持つ)。cas/ に何も無くても解決でき、読むと空。
            string directory = Path.Combine(Path.GetTempPath(), "ZenCasEmpty_" + Guid.NewGuid().ToString("N"));
            Directory.CreateDirectory(directory);
            try
            {
                var header = new AssetFileHeader { AssetId = AssetId.New(), AssetTypeId = new AssetTypeId(1), IsProduct = true };
                string path = Path.Combine(directory, "empty.znasset");
                File.WriteAllBytes(path, AssetFile.ToBytes(header, ReadOnlySpan<byte>.Empty,
                    new[] { new AssetFile.BulkChunkData(Array.Empty<byte>(), ContentAddressed: true) }, directory));
                string casDirectory = Path.Combine(directory, AssetCas.DirectoryName);
                if (Directory.Exists(casDirectory))
                {
                    Directory.Delete(casDirectory, recursive: true);
                }
                Assert.True(AssetFile.TryReadHeader(path, out AssetFileHeader read));
                Assert.Equal(0ul, read.BulkChunks[0].RawSize);
                Assert.True(AssetFile.BulkChunksResolvable(path, read));
                Assert.Empty(AssetFile.ReadBulkChunk(path, read.BulkChunks[0]));
            }
            finally
            {
                try { Directory.Delete(directory, recursive: true); } catch { }
            }
        }

        [Fact]
        public void Roundtrip_ScalarsAndImportMap()
        {
            var header = new AssetFileHeader
            {
                AssetId = new AssetId(0x1122334455667788ul, 0x99AABBCCDDEEFF00ul),
                AssetTypeId = new AssetTypeId(0xDEADBEEF),
                SchemaVersion = 7,
                InputHash = Hash(1),
                PayloadHash = Hash(100),
            };
            header.Imports.Add(new AssetImport(new AssetId(1, 2), new AssetTypeId(0x77), AssetRefKind.Hard));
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
                AssetTypeId = new AssetTypeId(5),
                SchemaVersion = 0xC0FFEE, // product では ProductVersion スロット
                IsProduct = true,
                RegistryMeta = new byte[] { 0x5A, 0x54, 0x46, 0x53, 1, 0 }, // 空 ZTFS
            };
            header.Exports.Add(new AssetExport(0, new AssetTypeId(5), 0, 0, 0, 1234));
            header.Exports.Add(new AssetExport(1, new AssetTypeId(9), 0, 2, 1234, 10));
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
            // inline 行は本体と一緒に書く(本体の無い inline 行は書けない。ソース内容ハッシュから漏れるため)。
            var header = new AssetFileHeader { AssetId = AssetId.New() };
            byte[] inlineBody = new byte[2048];
            File.WriteAllBytes(_path, AssetFile.ToBytes(header, new byte[] { 1, 2, 3, 4 }, new List<byte[]> { inlineBody }));
            Assert.True(AssetFile.TryReadHeader(_path, out AssetFileHeader readInline));
            BulkChunkRef inline = Assert.Single(readInline.BulkChunks);
            Assert.Equal(BulkChunkKind.InlineOffset, inline.Kind);
            Assert.Equal(2048ul, inline.RawSize);
            Assert.Equal(2048ul, inline.Size);
            Assert.Equal((ulong)new FileInfo(_path).Length - 2048ul, inline.Offset); // payload の直後 = ファイル末尾の 2048 B

            header = new AssetFileHeader { AssetId = AssetId.New() };
            header.BulkChunks.Add(new BulkChunkRef
            {
                Kind = BulkChunkKind.ContentHash,
                Codec = AssetCodec.Oodle,
                RawSize = 8192,
                Hash = Hash(42),
            });

            AssetFile.Save(_path, header, new byte[] { 1, 2, 3, 4 });

            Assert.True(AssetFile.TryReadHeader(_path, out AssetFileHeader read));
            BulkChunkRef cas = Assert.Single(read.BulkChunks);
            Assert.Equal(BulkChunkKind.ContentHash, cas.Kind);
            Assert.Equal(AssetCodec.Oodle, cas.Codec);
            Assert.Equal(8192ul, cas.RawSize);
        }

        [Fact]
        public void InlineBulk_CanBeReadLazily_FromChunkRef()
        {
            var header = new AssetFileHeader { AssetId = AssetId.New(), AssetTypeId = new AssetTypeId(12) };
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
            var header = new AssetFileHeader { AssetId = AssetId.New(), AssetTypeId = new AssetTypeId(9) };
            header.Imports.Add(new AssetImport(new AssetId(7, 8), AssetRefKind.Hard));

            // payload が巨大でも header 読みは前方の数百バイトしか触らない。
            byte[] bigPayload = new byte[5 * 1024 * 1024];
            AssetFile.Save(_path, header, bigPayload);

            Assert.True(AssetFile.TryReadHeader(_path, out AssetFileHeader read));
            Assert.Equal(new AssetTypeId(9), read.AssetTypeId);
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
