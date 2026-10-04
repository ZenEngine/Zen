using System;
using System.Buffers.Binary;
using System.Collections.Generic;
using System.IO;
using Xunit;
using ZenEditor.Core.Assets;

namespace ZenEditor.Tests
{
    /// <summary>
    /// ソース内容ハッシュ(SourceContentHash)と、それを使う識別値(SourceIdentity)の検証。Docs/Design/AssetSystemV2.md §6 の 8。
    /// 「cook の結果に効く部分が変われば値が変わる・効かない部分(サムネイル・inline bulk の位置)では変わらない」
    /// 「記録が嘘になる経路(旧 writer・PatchAssetId・末尾の切断)で古い鍵を返さない」を、わざと壊して確かめる。
    /// </summary>
    public sealed class SourceContentHashTests : IDisposable
    {
        private readonly string _root = Path.Combine(Path.GetTempPath(), "ZenSourceContentHashTests_" + Guid.NewGuid().ToString("N"));

        public SourceContentHashTests() => Directory.CreateDirectory(_root);

        public void Dispose()
        {
            try { Directory.Delete(_root, recursive: true); } catch (IOException) { }
        }

        private static AssetFileHeader MakeHeader(byte[]? thumbnail = null, string? editorMetadata = null)
        {
            var header = new AssetFileHeader
            {
                AssetId = new AssetId(0x1122334455667788ul, 0x99AABBCCDDEEFF00ul),
                AssetTypeId = new AssetTypeId(0xAB),
                SchemaVersion = 7,
                RegistryMeta = new byte[] { 0x5A, 0x54, 0x46, 0x53, 0x01, 0x00 },
                Thumbnail = thumbnail,
                EditorMetadata = editorMetadata,
            };
            header.Imports.Add(new AssetImport(new AssetId(1, 2), new AssetTypeId(0x77), AssetRefKind.Hard));
            return header;
        }

        private static byte[] Build(byte[]? thumbnail = null, string? editorMetadata = "{\"source\":\"a.png\"}",
            byte[]? payload = null, byte[]? bulk = null, Action<AssetFileHeader>? edit = null)
        {
            AssetFileHeader header = MakeHeader(thumbnail, editorMetadata);
            edit?.Invoke(header);
            return AssetFile.ToBytes(header, payload ?? new byte[] { 1, 2, 3 },
                new List<byte[]> { bulk ?? new byte[] { 9, 8, 7, 6, 5 } });
        }

        private string WriteFile(byte[] bytes, string name = "a.znasset")
        {
            string path = Path.Combine(_root, name);
            File.WriteAllBytes(path, bytes);
            return path;
        }

        private static string Identity(byte[] bytes) => SourceIdentity.OfBytes(bytes);

        [Fact]
        public void Writer_RecordsAHashThatMatchesTheRecomputedOne()
        {
            byte[] bytes = Build();
            Span<byte> stored = stackalloc byte[SourceContentHash.HashSize];
            Span<byte> computed = stackalloc byte[SourceContentHash.HashSize];
            Assert.True(SourceContentHash.TryReadStamped(bytes, stored));
            SourceContentHash.Compute(bytes, computed);
            Assert.True(stored.SequenceEqual(computed));
            Assert.Equal(SourceContentHash.Marker, BinaryPrimitives.ReadUInt32LittleEndian(bytes.AsSpan(108, 4)));
        }

        [Fact]
        public void ThumbnailOnlyChange_KeepsTheIdentity()
        {
            // サムネイルの有無・大きさで inline bulk の offset がずれても同じ値(offset は正準列に入れない)。
            string none = Identity(Build(thumbnail: null));
            string small = Identity(Build(thumbnail: new byte[] { 1, 2, 3 }));
            string large = Identity(Build(thumbnail: new byte[4096]));
            Assert.Equal(none, small);
            Assert.Equal(none, large);
        }

        [Fact]
        public void EveryCookInputChangesTheIdentity()
        {
            string baseline = Identity(Build());
            Assert.NotEqual(baseline, Identity(Build(payload: new byte[] { 1, 2, 4 })));
            Assert.NotEqual(baseline, Identity(Build(bulk: new byte[] { 9, 8, 7, 6, 4 })));
            Assert.NotEqual(baseline, Identity(Build(editorMetadata: "{\"source\":\"b.png\"}")));
            Assert.NotEqual(baseline, Identity(Build(edit: h => h.Imports.Add(new AssetImport(new AssetId(5, 6), AssetRefKind.Soft)))));
            Assert.NotEqual(baseline, Identity(Build(edit: h => h.RegistryMeta = new byte[] { 0x5A, 0x54, 0x46, 0x53, 0x01, 0x01 })));
            Assert.NotEqual(baseline, Identity(Build(edit: h => h.SchemaVersion = 8)));
            Assert.NotEqual(baseline, Identity(Build(edit: h => h.AssetTypeId = new AssetTypeId(0xAC))));
        }

        [Fact]
        public void CasBulkRowChange_ChangesTheIdentity()
        {
            byte[] Cas(byte value)
            {
                AssetFileHeader header = MakeHeader();
                return AssetFile.ToBytes(header, new byte[] { 1, 2, 3 },
                    new List<AssetFile.BulkChunkData> { new(new byte[] { value, value, value }, ContentAddressed: true) }, _root);
            }
            Assert.NotEqual(Identity(Cas(1)), Identity(Cas(2)));
        }

        /// <summary>旧 PatchAssetId(GUID だけ書き換え、ハッシュも印も残す)でも鍵は変わる(GUID は封筒から直接鍵へ入る)。</summary>
        [Fact]
        public void PatchAssetId_ChangesTheIdentityWhileTheRecordStaysTrue()
        {
            byte[] bytes = Build();
            string before = Identity(bytes);
            AssetFile.PatchAssetId(bytes, new AssetId(42, 43));
            Assert.NotEqual(before, Identity(bytes));

            Span<byte> stored = stackalloc byte[SourceContentHash.HashSize];
            Span<byte> computed = stackalloc byte[SourceContentHash.HashSize];
            Assert.True(SourceContentHash.TryReadStamped(bytes, stored));
            SourceContentHash.Compute(bytes, computed);
            Assert.True(stored.SequenceEqual(computed)); // GUID はハッシュに入らないので記録は嘘にならない
        }

        /// <summary>
        /// 旧 writer 相当(中身を変え、読んだ payloadHash をそのまま書き戻し、reserved に 0)= 印が消えて未記録 →
        /// その場の計算 = 新しい中身の値(古い記録を信じない)。
        /// </summary>
        [Fact]
        public void OldWriterThatCopiesTheStaleHash_IsTreatedAsUnrecorded()
        {
            byte[] original = Build();
            byte[] edited = Build(payload: new byte[] { 7, 7, 7 });
            original.AsSpan(72, 32).CopyTo(edited.AsSpan(72, 32)); // 古い記録を書き戻す
            BinaryPrimitives.WriteUInt32LittleEndian(edited.AsSpan(108, 4), 0); // 旧 writer は reserved に 0

            Assert.False(SourceContentHash.TryReadStamped(edited, stackalloc byte[SourceContentHash.HashSize]));
            Assert.NotEqual(Identity(original), Identity(edited));
            Assert.Equal(Identity(Build(payload: new byte[] { 7, 7, 7 })), Identity(edited));
        }

        /// <summary>移行(ハッシュ欄と印だけ書き足す)の前後で識別値が同じ = 再 cook されない。</summary>
        [Fact]
        public void RecordingTheHashInPlace_KeepsTheIdentity()
        {
            byte[] stamped = Build();
            byte[] unrecorded = (byte[])stamped.Clone();
            unrecorded.AsSpan(72, 32).Clear();
            BinaryPrimitives.WriteUInt32LittleEndian(unrecorded.AsSpan(108, 4), 0);

            string pathUnrecorded = WriteFile(unrecorded, "unrecorded.znasset");
            string before = SourceIdentity.OfFile(pathUnrecorded, "src");
            byte[] fixedBytes = File.ReadAllBytes(pathUnrecorded);
            SourceContentHash.Stamp(fixedBytes);
            Assert.Equal(stamped, fixedBytes); // 中身のバイト列は同じ(ハッシュ欄と印だけ)
            string after = SourceIdentity.OfFile(WriteFile(fixedBytes, "fixed.znasset"), "src");
            Assert.Equal(before, after);
        }

        [Fact]
        public void OfFileAndOfBytes_AgreeForStampedAndUnrecordedFiles()
        {
            byte[] stamped = Build(thumbnail: new byte[] { 1, 2 });
            Assert.Equal(SourceIdentity.OfBytes(stamped), SourceIdentity.OfFile(WriteFile(stamped, "s.znasset"), "dep"));

            byte[] unrecorded = (byte[])stamped.Clone();
            BinaryPrimitives.WriteUInt32LittleEndian(unrecorded.AsSpan(108, 4), 0);
            Assert.Equal(SourceIdentity.OfBytes(unrecorded), SourceIdentity.OfFile(WriteFile(unrecorded, "u.znasset"), "dep"));
            Assert.Equal(SourceIdentity.OfBytes(stamped), SourceIdentity.OfBytes(unrecorded));
        }

        /// <summary>inline bulk の末尾が切れたファイルは、記録があっても識別値を返さない(古い cook 結果を返さない)。</summary>
        [Fact]
        public void TruncatedInlineBulk_FailsInsteadOfTrustingTheRecord()
        {
            byte[] bytes = Build(bulk: new byte[64]);
            byte[] truncated = bytes.AsSpan(0, bytes.Length - 10).ToArray();
            string path = WriteFile(truncated);
            Assert.Throws<InvalidDataException>(() => SourceIdentity.OfFile(path, "src"));
            Assert.Throws<InvalidDataException>(() => SourceIdentity.OfBytes(truncated));
            // 依存の観測では「観測できない」(Unknown = stale 扱い)になる。
            Assert.Equal(CookDependencyObservation.Unknown, CookDependencyLocator.Observe(path, out _));
        }

        /// <summary>依存の観測(パス)と主ソースの識別値が同じ関数 = 記録と照合が食い違わない。</summary>
        [Fact]
        public void DependencyObservation_UsesTheSameIdentity()
        {
            byte[] bytes = Build();
            string path = WriteFile(bytes);
            Assert.Equal(CookDependencyObservation.Present, CookDependencyLocator.Observe(path, out string hash));
            Assert.Equal(SourceIdentity.OfFile(path, "src"), hash);
            Assert.Equal(SourceIdentity.OfBytes(bytes), hash);
        }

        [Fact]
        public void NonEnvelopeFile_UsesTheWholeFileHashAsBefore()
        {
            string path = WriteFile(new byte[] { 1, 2, 3, 4, 5 }, "shader.slang");
            Assert.Equal(AssetHash.OfFileHex(path), SourceIdentity.OfFile(path, "dep"));
            Assert.Equal(AssetHash.OfBytesHex(new byte[] { 1, 2, 3, 4, 5 }), SourceIdentity.OfBytes(new byte[] { 1, 2, 3, 4, 5 }));
        }

        /// <summary>記録を信じる範囲: 書き出し API を通らず中身だけ変えた(同じ長さ)ファイルは、識別値では見えず検査で見つかる。</summary>
        [Fact]
        public void ContentChangedOutsideTheWriter_IsFoundByRecomputing()
        {
            byte[] bytes = Build(payload: new byte[] { 1, 2, 3 });
            string trusted = Identity(bytes);
            bytes[^6] ^= 0xFF; // payload の 1 バイト(末尾 5 バイトは inline bulk)
            Assert.Equal(trusted, Identity(bytes)); // 記録を信じる(設計どおり。毎回は検査しない)

            Span<byte> stored = stackalloc byte[SourceContentHash.HashSize];
            Span<byte> computed = stackalloc byte[SourceContentHash.HashSize];
            Assert.True(SourceContentHash.TryReadStamped(bytes, stored));
            SourceContentHash.Compute(bytes, computed);
            Assert.False(stored.SequenceEqual(computed)); // verify-hashes はここで食い違いを出す
        }

        [Fact]
        public void WriteWithInlineBulkRows_Throws()
        {
            AssetFileHeader header = MakeHeader();
            header.BulkChunks.Add(new BulkChunkRef { Kind = BulkChunkKind.InlineOffset, RawSize = 4, Size = 4, Offset = 0 });
            using var stream = new MemoryStream();
            Assert.Throws<InvalidOperationException>(() => AssetFile.Write(stream, header, new byte[] { 1 }));
        }
    }
}
