using System;
using System.Buffers;
using System.Buffers.Binary;
using System.Collections.Generic;
using System.IO;
using System.Runtime.InteropServices;
using System.Text;
using Microsoft.Win32.SafeHandles;

namespace ZenEditor.Core.Assets
{
    /// <summary>内容ハッシュ(256bit)。identity ではなく検証/キーに使う。C++ <c>zen::ContentHash</c> と同一。</summary>
    public readonly struct ContentHash
    {
        public const int Size = 32;
        private readonly byte[]? _bytes;

        public ContentHash(ReadOnlySpan<byte> bytes)
        {
            if (bytes.Length != Size)
            {
                throw new ArgumentException($"ContentHash は {Size} バイト必須です。", nameof(bytes));
            }
            _bytes = bytes.ToArray();
        }

        public static ContentHash Zero => default;

        /// <summary>32 バイトの宛先へ書き出す(未設定ならゼロ)。</summary>
        public void WriteTo(Span<byte> destination)
        {
            if (_bytes != null)
            {
                _bytes.CopyTo(destination);
            }
            else
            {
                destination[..Size].Clear();
            }
        }
    }

    public enum AssetSectionTag : uint
    {
        Imports = 1,
        SoftRefs = 2,
        BulkIndex = 3,
        Debug = 4,
        Payload = 5,

        /// <summary>エディタ用サムネイル(自己記述 blob)。cook で剥がす。ランタイムは読まない。</summary>
        Thumbnail = 6,
    }

    public enum AssetCodec : ushort
    {
        None = 0,
        LZ4 = 1,
        Oodle = 2,
        Zstd = 3,
    }

    public enum BulkChunkKind : uint
    {
        InlineOffset = 0,
        ContentHash = 1,
    }

    /// <summary>bulk/派生チャンクへの参照。loose=ファイル内 offset / pack・CAS=content hash。</summary>
    public readonly record struct BulkChunkRef
    {
        public BulkChunkKind Kind { get; init; }
        public AssetCodec Codec { get; init; }
        public ulong RawSize { get; init; }

        // Kind == InlineOffset のとき有効
        public ulong Offset { get; init; }
        public ulong Size { get; init; }

        // Kind == ContentHash のとき有効
        public ContentHash Hash { get; init; }
    }

    /// <summary>アセットファイルのエンベロープ。C++ <c>zen::AssetFileHeader</c> と対。</summary>
    public sealed class AssetFileHeader
    {
        public AssetId AssetId { get; set; }
        public uint AssetTypeId { get; set; }
        public uint SchemaVersion { get; set; }
        public ContentHash InputHash { get; set; }
        public ContentHash PayloadHash { get; set; }
        public List<AssetId> Imports { get; } = new();
        public List<AssetId> SoftReferences { get; } = new();
        public List<BulkChunkRef> BulkChunks { get; } = new();

        /// <summary>
        /// エディタ専用メタデータ(Debug セクションへ UTF-8 で格納)。インポート元の追跡(再インポート)等に使う。
        /// cook 時には剥がす想定で、ランタイムは読まない。
        /// </summary>
        public string? EditorMetadata { get; set; }

        /// <summary>
        /// エディタ用サムネイル blob(Thumbnail セクションへ格納)。書き込み時に設定すると焼かれる。
        /// 読み込み時は本体を読まず位置だけ記録する(<see cref="AssetFile.ReadThumbnail"/> で遅延読み)。
        /// </summary>
        public byte[]? Thumbnail { get; set; }

        /// <summary>読み込み時のみ設定:Payload セクションのファイル内オフセット/長さ(props 復元用)。書き込み時は無視。</summary>
        public long PayloadOffset { get; set; }
        public int PayloadLength { get; set; }

        /// <summary>読み込み時のみ設定:Thumbnail セクションのファイル内オフセット/長さ。書き込み時は無視。</summary>
        public long ThumbnailOffset { get; set; }
        public int ThumbnailLength { get; set; }
    }

    /// <summary>
    /// アセットファイル(エンベロープ + セクションディレクトリ + 各セクション)の書き出し。
    /// レイアウトは C++ <c>ZnAsset/AssetFile.h</c> と完全一致(little-endian・固定幅・暗黙パディングなし)。
    /// payload は当面オペーク(Payload セクションにバイト列として末尾へ格納するだけ)。
    ///
    /// 書き出しは Stream へ直接ストリームする(ファイル全体や payload のコピーを作らない)。
    /// 保持メモリは「エンベロープ + ディレクトリ + 小セクション1個」分のみ。
    /// </summary>
    public static class AssetFile
    {
        /// <summary>Zen 独自アセットファイルの拡張子。</summary>
        public const string Extension = ".znasset";

        private const uint Magic = 0x53414E5Au;   // "ZNAS"
        private const uint FormatVersion = 1;
        private const int EnvelopeSize = 112;      // sizeof(PackageHeader)
        private const int SectionEntrySize = 32;   // sizeof(SectionEntry)
        private const int DiskChunkSize = 48;      // sizeof(DiskChunkRef)
        private const int GuidSize = 16;
        private const int MaxSections = 6;         // Imports / SoftRefs / BulkIndex / Debug / Thumbnail / Payload

        private const uint FlagHasBulk = 1u << 0;

        public static void Save(string path, AssetFileHeader header, ReadOnlySpan<byte> payload)
        {
            if (!header.AssetId.IsValid)
            {
                throw new ArgumentException("AssetId が未設定です。", nameof(header));
            }

            string? directory = Path.GetDirectoryName(path);
            if (!string.IsNullOrEmpty(directory))
            {
                Directory.CreateDirectory(directory);
            }

            using var stream = new FileStream(path, FileMode.Create, FileAccess.Write, FileShare.None);
            Write(stream, header, payload);
        }

        /// <summary>エンベロープ+ディレクトリ+各セクションを順に Stream へ書く。payload は直書き(コピーなし)。</summary>
        public static void Write(Stream stream, AssetFileHeader header, ReadOnlySpan<byte> payload)
        {
            // 1) 存在するセクションを順序付きで列挙(順序: Imports → SoftRefs → BulkIndex → Debug → Payload)。
            //    Payload は常に最後・常に存在。サイズだけ確定させ、本体は materialize しない。
            byte[]? debugBytes = string.IsNullOrEmpty(header.EditorMetadata) ? null : Encoding.UTF8.GetBytes(header.EditorMetadata);

            Span<AssetSectionTag> tags = stackalloc AssetSectionTag[MaxSections];
            Span<long> sizes = stackalloc long[MaxSections];
            int count = 0;
            if (header.Imports.Count > 0)
            {
                tags[count] = AssetSectionTag.Imports;
                sizes[count++] = (long)header.Imports.Count * GuidSize;
            }
            if (header.SoftReferences.Count > 0)
            {
                tags[count] = AssetSectionTag.SoftRefs;
                sizes[count++] = (long)header.SoftReferences.Count * GuidSize;
            }
            if (header.BulkChunks.Count > 0)
            {
                tags[count] = AssetSectionTag.BulkIndex;
                sizes[count++] = (long)header.BulkChunks.Count * DiskChunkSize;
            }
            if (debugBytes != null)
            {
                tags[count] = AssetSectionTag.Debug;
                sizes[count++] = debugBytes.Length;
            }
            byte[]? thumbnailBytes = header.Thumbnail is { Length: > 0 } ? header.Thumbnail : null;
            if (thumbnailBytes != null)
            {
                tags[count] = AssetSectionTag.Thumbnail;
                sizes[count++] = thumbnailBytes.Length;
            }
            tags[count] = AssetSectionTag.Payload;
            sizes[count++] = payload.Length;

            int headerSize = EnvelopeSize + count * SectionEntrySize;

            // 2) エンベロープ + ディレクトリを1つの小バッファへ詰めて一括 write。
            Span<byte> head = stackalloc byte[EnvelopeSize + MaxSections * SectionEntrySize];
            head = head[..headerSize];

            WriteU32(head, 0, Magic);
            WriteU32(head, 4, FormatVersion);
            WriteU32(head, 8, header.BulkChunks.Count > 0 ? FlagHasBulk : 0u);
            WriteU32(head, 12, (uint)headerSize);
            WriteU64(head, 16, header.AssetId.Low);
            WriteU64(head, 24, header.AssetId.High);
            WriteU32(head, 32, header.AssetTypeId);
            WriteU32(head, 36, header.SchemaVersion);
            header.InputHash.WriteTo(head.Slice(40, ContentHash.Size));
            header.PayloadHash.WriteTo(head.Slice(72, ContentHash.Size));
            WriteU32(head, 104, (uint)count);
            WriteU32(head, 108, 0); // reserved

            long cursor = headerSize;
            for (int i = 0; i < count; ++i)
            {
                int at = EnvelopeSize + i * SectionEntrySize;
                WriteU32(head, at + 0, (uint)tags[i]);
                WriteU16(head, at + 4, 0); // flags
                WriteU16(head, at + 6, (ushort)AssetCodec.None);
                WriteU64(head, at + 8, (ulong)cursor);
                WriteU64(head, at + 16, (ulong)sizes[i]);
                WriteU64(head, at + 24, (ulong)sizes[i]); // rawSize（無圧縮）
                cursor += sizes[i];
            }
            stream.Write(head);

            // 3) セクション本体を直書き。payload はコピーせずそのまま流す。
            if (header.Imports.Count > 0)
            {
                WriteGuids(stream, header.Imports);
            }
            if (header.SoftReferences.Count > 0)
            {
                WriteGuids(stream, header.SoftReferences);
            }
            if (header.BulkChunks.Count > 0)
            {
                WriteChunks(stream, header.BulkChunks);
            }
            if (debugBytes != null)
            {
                stream.Write(debugBytes);
            }
            if (thumbnailBytes != null)
            {
                stream.Write(thumbnailBytes);
            }
            stream.Write(payload);
        }

        /// <summary>主にテスト/インメモリ用。中身は <see cref="Write"/> と同一。</summary>
        public static byte[] ToBytes(AssetFileHeader header, ReadOnlySpan<byte> payload)
        {
            using var stream = new MemoryStream();
            Write(stream, header, payload);
            return stream.ToArray();
        }

        /// <summary>
        /// props payload(Payload セクション)+ bulk(末尾に連結し BulkIndex の ChunkRef が指す)をまとめて書く。
        /// レイアウト: …[BulkIndex][Debug][Payload=props][bulk0][bulk1]…。bulk のオフセットは BulkIndex に焼く。
        /// </summary>
        public static byte[] ToBytes(AssetFileHeader header, ReadOnlySpan<byte> payload, IReadOnlyList<byte[]> bulk)
        {
            header.BulkChunks.Clear();
            for (int i = 0; i < bulk.Count; i++)
            {
                header.BulkChunks.Add(new BulkChunkRef()); // count を確定(BulkIndex セクションのサイズ計算用)
            }

            long offset = CalculatePayloadOffset(header) + payload.Length; // Payload(props)直後から bulk
            for (int i = 0; i < bulk.Count; i++)
            {
                header.BulkChunks[i] = new BulkChunkRef
                {
                    Kind = BulkChunkKind.InlineOffset,
                    Codec = AssetCodec.None,
                    RawSize = (ulong)bulk[i].LongLength,
                    Size = (ulong)bulk[i].LongLength,
                    Offset = (ulong)offset,
                };
                offset += bulk[i].LongLength;
            }

            using var stream = new MemoryStream();
            Write(stream, header, payload);          // envelope..Payload(props)
            foreach (byte[] chunk in bulk)
            {
                stream.Write(chunk, 0, chunk.Length); // 末尾に bulk
            }
            return stream.ToArray();
        }

        /// <summary>props 無し・単一 bulk(エンコード済み画像など)を埋め込む簡易版。</summary>
        public static byte[] ToBytesWithInlineBulk(AssetFileHeader header, ReadOnlySpan<byte> payload) =>
            ToBytes(header, ReadOnlySpan<byte>.Empty, new[] { payload.ToArray() });

        /// <summary>Payload セクション(props)を読む。<see cref="TryReadHeader"/> が記録した位置を使う。</summary>
        public static byte[] ReadPayload(string path, AssetFileHeader header)
        {
            if (header.PayloadLength <= 0)
            {
                return Array.Empty<byte>();
            }
            using SafeFileHandle handle = File.OpenHandle(path, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete);
            byte[] bytes = new byte[header.PayloadLength];
            if (ReadAt(handle, bytes, header.PayloadOffset) != bytes.Length)
            {
                throw new EndOfStreamException("Could not read the full payload section.");
            }
            return bytes;
        }

        /// <summary>Thumbnail セクション(サムネイル blob)を読む。無ければ空配列。</summary>
        public static byte[] ReadThumbnail(string path, AssetFileHeader header)
        {
            if (header.ThumbnailLength <= 0)
            {
                return Array.Empty<byte>();
            }
            using SafeFileHandle handle = File.OpenHandle(path, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete);
            byte[] bytes = new byte[header.ThumbnailLength];
            if (ReadAt(handle, bytes, header.ThumbnailOffset) != bytes.Length)
            {
                throw new EndOfStreamException("Could not read the full thumbnail section.");
            }
            return bytes;
        }

        public static byte[] ReadBulkChunk(string path, BulkChunkRef chunk)
        {
            if (chunk.Kind != BulkChunkKind.InlineOffset)
            {
                throw new NotSupportedException($"Bulk chunk kind is not supported by file-local reader: {chunk.Kind}");
            }
            if (chunk.Size > int.MaxValue)
            {
                throw new NotSupportedException($"Bulk chunk is too large to read into memory: {chunk.Size} bytes");
            }

            using SafeFileHandle handle = File.OpenHandle(path, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete);
            long fileSize = RandomAccess.GetLength(handle);
            if (chunk.Offset > (ulong)fileSize || chunk.Size > (ulong)fileSize - chunk.Offset)
            {
                throw new InvalidDataException("Bulk chunk range is outside the asset file.");
            }

            byte[] bytes = new byte[(int)chunk.Size];
            int read = ReadAt(handle, bytes, (long)chunk.Offset);
            if (read != bytes.Length)
            {
                throw new EndOfStreamException("Could not read the full bulk chunk.");
            }
            return bytes;
        }

        private static long CalculatePayloadOffset(AssetFileHeader header)
        {
            int sectionCount = 1;
            long bodySize = 0;
            if (header.Imports.Count > 0)
            {
                sectionCount++;
                bodySize += (long)header.Imports.Count * GuidSize;
            }
            if (header.SoftReferences.Count > 0)
            {
                sectionCount++;
                bodySize += (long)header.SoftReferences.Count * GuidSize;
            }
            if (header.BulkChunks.Count > 0)
            {
                sectionCount++;
                bodySize += (long)header.BulkChunks.Count * DiskChunkSize;
            }
            if (!string.IsNullOrEmpty(header.EditorMetadata))
            {
                sectionCount++;
                bodySize += Encoding.UTF8.GetByteCount(header.EditorMetadata);
            }
            if (header.Thumbnail is { Length: > 0 } thumbnail)
            {
                sectionCount++;
                bodySize += thumbnail.Length;
            }
            return EnvelopeSize + sectionCount * SectionEntrySize + bodySize;
        }

        // 先頭をまとめて読む推測サイズ。envelope+dir+Imports/SoftRefs/BulkIndex はほぼ確実にこの中に収まり、
        // payload(末尾)には触れない。これに収まる限り read syscall は 1 ファイル 1 回。
        private const int SpeculativeReadSize = 8192;

        /// <summary>
        /// ヘッダだけを超高速に読む(payload は読まない)。レジストリスキャン・依存グラフ構築用。
        /// FileStream を介さず <see cref="RandomAccess"/> + プールバッファ + in-place パースで、
        /// ホットパスのヒープ確保は「返す List の中身」だけ。C++ <c>ReadAssetFileHeader</c> と等価。
        /// </summary>
        public static bool TryReadHeader(string path, out AssetFileHeader header)
        {
            header = new AssetFileHeader();
            using SafeFileHandle handle = File.OpenHandle(path, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete);
            long fileSize = RandomAccess.GetLength(handle);
            if (fileSize < EnvelopeSize)
            {
                return false;
            }

            int initial = (int)Math.Min(fileSize, SpeculativeReadSize);
            byte[] rented = ArrayPool<byte>.Shared.Rent(initial);
            try
            {
                int got = ReadAt(handle, rented.AsSpan(0, initial), 0);
                if (got < EnvelopeSize
                    || !TryValidateEnvelope(rented.AsSpan(0, got), fileSize, out int sectionCount, out int headerSize))
                {
                    return false;
                }

                // セクション数が多く envelope+dir が推測サイズを超えた場合だけ読み直す(稀)。
                if (got < headerSize)
                {
                    ArrayPool<byte>.Shared.Return(rented);
                    rented = ArrayPool<byte>.Shared.Rent(headerSize);
                    got = ReadAt(handle, rented.AsSpan(0, headerSize), 0);
                    if (got < headerSize)
                    {
                        return false;
                    }
                }

                ReadScalars(rented.AsSpan(0, got), header);

                for (int i = 0; i < sectionCount; ++i)
                {
                    int at = EnvelopeSize + i * SectionEntrySize;
                    ReadOnlySpan<byte> dir = rented.AsSpan(at, SectionEntrySize);
                    var tag = (AssetSectionTag)BinaryPrimitives.ReadUInt32LittleEndian(dir);
                    ushort flags = BinaryPrimitives.ReadUInt16LittleEndian(dir.Slice(4, 2));
                    ulong offset = BinaryPrimitives.ReadUInt64LittleEndian(dir.Slice(8, 8));
                    ulong size = BinaryPrimitives.ReadUInt64LittleEndian(dir.Slice(16, 8));

                    if (offset < (ulong)headerSize || offset > (ulong)fileSize || size > (ulong)fileSize - offset)
                    {
                        return false;
                    }
                    if (!IsKnownTag(tag))
                    {
                        if ((flags & 1) != 0)
                        {
                            return false; // 知らない Required は扱えない
                        }
                        continue;
                    }
                    if (tag == AssetSectionTag.Payload)
                    {
                        // payload 本体は読まない(末尾・巨大)。位置だけ記録し、必要時に ReadPayload で読む。
                        header.PayloadOffset = (long)offset;
                        header.PayloadLength = (int)size;
                        continue;
                    }
                    if (tag == AssetSectionTag.Thumbnail)
                    {
                        // サムネ本体もスキャンでは読まない(コンテンツブラウザが ReadThumbnail で遅延読み)。
                        header.ThumbnailOffset = (long)offset;
                        header.ThumbnailLength = (int)size;
                        continue;
                    }
                    if (tag != AssetSectionTag.Imports && tag != AssetSectionTag.SoftRefs
                        && tag != AssetSectionTag.BulkIndex && tag != AssetSectionTag.Debug)
                    {
                        continue;
                    }

                    // 本体は基本もう手元のバッファ内。外れた時だけ追加 read。
                    byte[]? bodyRent = null;
                    ReadOnlySpan<byte> body;
                    if (offset + size <= (ulong)got)
                    {
                        body = rented.AsSpan((int)offset, (int)size);
                    }
                    else
                    {
                        bodyRent = ArrayPool<byte>.Shared.Rent((int)size);
                        if (ReadAt(handle, bodyRent.AsSpan(0, (int)size), (long)offset) < (int)size)
                        {
                            ArrayPool<byte>.Shared.Return(bodyRent);
                            return false;
                        }
                        body = bodyRent.AsSpan(0, (int)size);
                    }

                    bool ok = true;
                    switch (tag)
                    {
                        case AssetSectionTag.Imports: ok = ParseGuids(body, header.Imports); break;
                        case AssetSectionTag.SoftRefs: ok = ParseGuids(body, header.SoftReferences); break;
                        case AssetSectionTag.BulkIndex: ok = ParseChunks(body, header.BulkChunks); break;
                        case AssetSectionTag.Debug: header.EditorMetadata = Encoding.UTF8.GetString(body); break;
                    }
                    if (bodyRent != null)
                    {
                        ArrayPool<byte>.Shared.Return(bodyRent);
                    }
                    if (!ok)
                    {
                        return false;
                    }
                }

                return true;
            }
            finally
            {
                ArrayPool<byte>.Shared.Return(rented);
            }
        }

        private static int ReadAt(SafeFileHandle handle, Span<byte> buffer, long offset)
        {
            int total = 0;
            while (total < buffer.Length)
            {
                int read = RandomAccess.Read(handle, buffer[total..], offset + total);
                if (read == 0)
                {
                    break;
                }
                total += read;
            }
            return total;
        }

        private static bool TryValidateEnvelope(ReadOnlySpan<byte> head, long fileSize, out int sectionCount, out int headerSize)
        {
            sectionCount = 0;
            headerSize = 0;
            if (head.Length < EnvelopeSize
                || BinaryPrimitives.ReadUInt32LittleEndian(head) != Magic
                || BinaryPrimitives.ReadUInt32LittleEndian(head.Slice(4, 4)) != FormatVersion)
            {
                return false;
            }
            uint hs = BinaryPrimitives.ReadUInt32LittleEndian(head.Slice(12, 4));
            uint sc = BinaryPrimitives.ReadUInt32LittleEndian(head.Slice(104, 4));
            long expected = EnvelopeSize + (long)sc * SectionEntrySize;
            if (hs != expected || fileSize < expected)
            {
                return false;
            }
            sectionCount = (int)sc;
            headerSize = (int)hs;
            return true;
        }

        private static void ReadScalars(ReadOnlySpan<byte> head, AssetFileHeader header)
        {
            header.AssetId = new AssetId(
                BinaryPrimitives.ReadUInt64LittleEndian(head.Slice(16, 8)),
                BinaryPrimitives.ReadUInt64LittleEndian(head.Slice(24, 8)));
            header.AssetTypeId = BinaryPrimitives.ReadUInt32LittleEndian(head.Slice(32, 4));
            header.SchemaVersion = BinaryPrimitives.ReadUInt32LittleEndian(head.Slice(36, 4));
            header.InputHash = new ContentHash(head.Slice(40, ContentHash.Size));
            header.PayloadHash = new ContentHash(head.Slice(72, ContentHash.Size));
        }

        private static bool IsKnownTag(AssetSectionTag tag) => tag is
            AssetSectionTag.Imports or AssetSectionTag.SoftRefs or AssetSectionTag.BulkIndex
            or AssetSectionTag.Debug or AssetSectionTag.Payload or AssetSectionTag.Thumbnail;

        private static bool ParseGuids(ReadOnlySpan<byte> body, List<AssetId> output)
        {
            if (body.Length % GuidSize != 0)
            {
                return false;
            }
            output.Clear();
            output.AddRange(MemoryMarshal.Cast<byte, AssetId>(body)); // zero-copy 再解釈(x64/ARM64 は LE)
            return true;
        }

        private static bool ParseChunks(ReadOnlySpan<byte> body, List<BulkChunkRef> output)
        {
            if (body.Length % DiskChunkSize != 0)
            {
                return false;
            }
            output.Clear();
            int count = body.Length / DiskChunkSize;
            for (int i = 0; i < count; ++i)
            {
                ReadOnlySpan<byte> d = body.Slice(i * DiskChunkSize, DiskChunkSize);
                var kind = (BulkChunkKind)BinaryPrimitives.ReadUInt32LittleEndian(d);
                var codec = (AssetCodec)(ushort)BinaryPrimitives.ReadUInt32LittleEndian(d.Slice(4, 4));
                ulong rawSize = BinaryPrimitives.ReadUInt64LittleEndian(d.Slice(8, 8));
                ReadOnlySpan<byte> loc = d.Slice(16, 32);
                output.Add(kind == BulkChunkKind.ContentHash
                    ? new BulkChunkRef { Kind = kind, Codec = codec, RawSize = rawSize, Hash = new ContentHash(loc) }
                    : new BulkChunkRef
                    {
                        Kind = kind,
                        Codec = codec,
                        RawSize = rawSize,
                        Offset = BinaryPrimitives.ReadUInt64LittleEndian(loc),
                        Size = BinaryPrimitives.ReadUInt64LittleEndian(loc.Slice(8, 8)),
                    });
            }
            return true;
        }

        private static void WriteGuids(Stream stream, List<AssetId> guids)
        {
            Span<byte> buffer = stackalloc byte[GuidSize];
            foreach (AssetId guid in guids)
            {
                WriteU64(buffer, 0, guid.Low);
                WriteU64(buffer, 8, guid.High);
                stream.Write(buffer);
            }
        }

        private static void WriteChunks(Stream stream, List<BulkChunkRef> chunks)
        {
            Span<byte> buffer = stackalloc byte[DiskChunkSize];
            foreach (BulkChunkRef chunk in chunks)
            {
                buffer.Clear();
                WriteU32(buffer, 0, (uint)chunk.Kind);
                WriteU32(buffer, 4, (uint)chunk.Codec);
                WriteU64(buffer, 8, chunk.RawSize);
                Span<byte> loc = buffer.Slice(16, 32);
                if (chunk.Kind == BulkChunkKind.ContentHash)
                {
                    chunk.Hash.WriteTo(loc);
                }
                else
                {
                    WriteU64(loc, 0, chunk.Offset);
                    WriteU64(loc, 8, chunk.Size);
                }
                stream.Write(buffer);
            }
        }

        private static void WriteU16(Span<byte> span, int offset, ushort value) =>
            BinaryPrimitives.WriteUInt16LittleEndian(span.Slice(offset, 2), value);

        private static void WriteU32(Span<byte> span, int offset, uint value) =>
            BinaryPrimitives.WriteUInt32LittleEndian(span.Slice(offset, 4), value);

        private static void WriteU64(Span<byte> span, int offset, ulong value) =>
            BinaryPrimitives.WriteUInt64LittleEndian(span.Slice(offset, 8), value);
    }
}
