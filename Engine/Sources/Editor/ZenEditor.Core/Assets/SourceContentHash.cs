using System;
using System.Buffers.Binary;
using System.IO;
using System.IO.Hashing;
using Microsoft.Win32.SafeHandles;
using ZenEditor.Core.Diagnostics;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// ソース内容ハッシュ(SourceContentHash v1。設計 = AssetSystemV2.md §6「ソース内容ハッシュの埋め込み」)。
    /// 書き手(<see cref="AssetFile"/> の全書き出し口と C++ の SaveAssetFile 系)が書くときに 1 回だけ計算して封筒に入れ、
    /// cook の鍵を作る側(<see cref="SourceIdentity"/>)は封筒を読むだけにする。
    ///
    /// <para>
    /// 正準列 = SectionDir の順に Thumbnail 以外の各セクションの <c>tag(u32) + 長さ(u64) + 本体</c>
    /// (BulkIndex の InlineOffset 行は offset を 0 にする)→ InlineOffset の bulk 本体を BulkIndex の順に <c>長さ(u64) + 本体</c>。
    /// 封筒の値(formatVersion / flags / assetGuid / assetTypeId / schemaVersion)は入れない — 鍵へ直接入れる
    /// (<see cref="Identity"/>)。封筒をその場で書き換える <c>PatchAssetId</c> があっても記録値が嘘にならない。
    /// </para>
    /// <para>
    /// 置き場 = 封筒の payloadHash 欄: [72..88) = XXH3-128 の正準形(ビッグエンディアン。C++ <c>XXH128_canonicalFromHash</c> と同じ)、
    /// [88] = 種別 1、[89..104) = 0。有効の印 = reserved 欄 [108..112) = <see cref="Marker"/>。旧 writer は reserved に 0 を書くので、
    /// 旧ツールが書いたファイル(古い payloadHash を書き戻していても)は印が消えて未記録として扱われる。
    /// </para>
    /// </summary>
    public static class SourceContentHash
    {
        /// <summary>有効の印('Z' 'S' 'H' '1' を little-endian の u32 で)。</summary>
        public const uint Marker = 0x3148535Au;

        public const byte KindV1 = 1;
        public const int HashSize = 16;

        internal const int HashOffset = 72;
        internal const int KindOffset = HashOffset + HashSize;
        internal const int HashFieldSize = 32;
        internal const int MarkerOffset = 108;

        private const uint Magic = 0x53414E5Au; // "ZNAS"
        internal const int EnvelopeSize = 112;
        private const int SectionEntrySize = 32;
        private const int DiskChunkSize = 48;
        private const int MaxSections = 64; // 読み手の上限(知らないセクションも数える。書き手は 9)

        /// <summary>先頭 4 バイトが ZNAS の magic か。</summary>
        public static bool HasEnvelopeMagic(ReadOnlySpan<byte> head) =>
            head.Length >= 4 && BinaryPrimitives.ReadUInt32LittleEndian(head) == Magic;

        /// <summary>
        /// 書き上がったファイルのバイト列にハッシュと印を入れる(書き出し口の最後に呼ぶ)。
        /// 構造が壊れていれば(セクションや inline bulk がファイルの外を指す)<see cref="InvalidDataException"/>。
        /// </summary>
        public static void Stamp(Span<byte> file)
        {
            Span<byte> hash = stackalloc byte[HashSize];
            Compute(file, hash);
            Span<byte> field = file.Slice(HashOffset, HashFieldSize);
            field.Clear();
            hash.CopyTo(field);
            field[HashSize] = KindV1;
            BinaryPrimitives.WriteUInt32LittleEndian(file.Slice(MarkerOffset, 4), Marker);
        }

        /// <summary>ファイル全体のバイト列から正準ハッシュを計算する(封筒の記録は見ない)。</summary>
        public static void Compute(ReadOnlySpan<byte> file, Span<byte> destination)
        {
            if (!HasEnvelopeMagic(file))
            {
                throw new InvalidDataException("Not a ZNAS envelope.");
            }
            int headerSize = ReadHeaderSize(file, file.Length);
            ReadOnlySpan<byte> head = file[..headerSize];
            ValidateDirectory(head, file.Length);
            ReadOnlySpan<byte> bulkIndex = FindSection(head, AssetSectionTag.BulkIndex, out long bulkOffset, out long bulkSize)
                ? file.Slice((int)bulkOffset, (int)bulkSize) : ReadOnlySpan<byte>.Empty;
            ValidateBulkIndex(bulkIndex, headerSize, file.Length);

            var hash = new XxHash128();
            Span<byte> prefix = stackalloc byte[12];
            int count = SectionCount(head);
            for (int i = 0; i < count; ++i)
            {
                ReadOnlySpan<byte> entry = head.Slice(EnvelopeSize + i * SectionEntrySize, SectionEntrySize);
                var tag = (AssetSectionTag)BinaryPrimitives.ReadUInt32LittleEndian(entry);
                if (tag == AssetSectionTag.Thumbnail)
                {
                    continue; // cook の結果に効かない唯一のセクション(サムネイルの後書きで再 cook しない)
                }
                long offset = (long)BinaryPrimitives.ReadUInt64LittleEndian(entry.Slice(8, 8));
                long size = (long)BinaryPrimitives.ReadUInt64LittleEndian(entry.Slice(16, 8));
                BinaryPrimitives.WriteUInt32LittleEndian(prefix, (uint)tag);
                BinaryPrimitives.WriteUInt64LittleEndian(prefix[4..], (ulong)size);
                hash.Append(prefix);
                ReadOnlySpan<byte> body = file.Slice((int)offset, (int)size);
                if (tag == AssetSectionTag.BulkIndex)
                {
                    AppendBulkIndexWithoutInlineOffsets(hash, body);
                }
                else
                {
                    hash.Append(body);
                }
            }
            for (int row = 0; row < bulkIndex.Length / DiskChunkSize; ++row)
            {
                ReadOnlySpan<byte> chunk = bulkIndex.Slice(row * DiskChunkSize, DiskChunkSize);
                if (BinaryPrimitives.ReadUInt32LittleEndian(chunk) != (uint)BulkChunkKind.InlineOffset)
                {
                    continue;
                }
                long offset = (long)BinaryPrimitives.ReadUInt64LittleEndian(chunk.Slice(16, 8));
                long size = (long)BinaryPrimitives.ReadUInt64LittleEndian(chunk.Slice(24, 8));
                BinaryPrimitives.WriteUInt64LittleEndian(prefix, (ulong)size);
                hash.Append(prefix[..8]);
                hash.Append(file.Slice((int)offset, (int)size));
            }
            hash.GetCurrentHash(destination[..HashSize]);
        }

        /// <summary>封筒に有効な記録(印+種別 1)があれば、その 16 バイトを返す。</summary>
        public static bool TryReadStamped(ReadOnlySpan<byte> envelope, Span<byte> destination)
        {
            if (envelope.Length < EnvelopeSize
                || BinaryPrimitives.ReadUInt32LittleEndian(envelope.Slice(MarkerOffset, 4)) != Marker
                || envelope[KindOffset] != KindV1)
            {
                return false;
            }
            envelope.Slice(HashOffset, HashSize).CopyTo(destination);
            return true;
        }

        /// <summary>
        /// 鍵に入れる識別値 = 封筒の値(その場で読んだもの)+ SourceContentHash。
        /// 接頭辞 <c>znas1:</c> はファイル全体のハッシュ(.znasset でないソース)と混ざらないための区別。
        /// </summary>
        public static string Identity(ReadOnlySpan<byte> envelope, ReadOnlySpan<byte> contentHash)
        {
            uint formatVersion = BinaryPrimitives.ReadUInt32LittleEndian(envelope.Slice(4, 4));
            uint flags = BinaryPrimitives.ReadUInt32LittleEndian(envelope.Slice(8, 4));
            uint typeId = BinaryPrimitives.ReadUInt32LittleEndian(envelope.Slice(32, 4));
            uint schemaVersion = BinaryPrimitives.ReadUInt32LittleEndian(envelope.Slice(36, 4));
            return "znas1:" + formatVersion.ToString("X") + ":" + flags.ToString("X8") + ":" + typeId.ToString("X8")
                + ":" + schemaVersion.ToString("X8") + ":" + Convert.ToHexString(envelope.Slice(16, 16))
                + ":" + Convert.ToHexString(contentHash[..HashSize]);
        }

        /// <summary>封筒の headerSize を読み、セクション数と整合しファイルに収まることを確かめる。</summary>
        internal static int ReadHeaderSize(ReadOnlySpan<byte> envelope, long fileLength)
        {
            if (envelope.Length < EnvelopeSize || fileLength < EnvelopeSize)
            {
                throw new InvalidDataException("ZNAS envelope is truncated.");
            }
            uint headerSize = BinaryPrimitives.ReadUInt32LittleEndian(envelope.Slice(12, 4));
            uint count = BinaryPrimitives.ReadUInt32LittleEndian(envelope.Slice(104, 4));
            if (count == 0 || count > MaxSections || headerSize != EnvelopeSize + count * SectionEntrySize
                || headerSize > fileLength)
            {
                throw new InvalidDataException("ZNAS section directory is malformed or truncated.");
            }
            return (int)headerSize;
        }

        /// <summary>各セクションがヘッダの後ろ・ファイルの内側に収まることを確かめる。</summary>
        internal static void ValidateDirectory(ReadOnlySpan<byte> head, long fileLength)
        {
            int count = SectionCount(head);
            for (int i = 0; i < count; ++i)
            {
                ReadOnlySpan<byte> entry = head.Slice(EnvelopeSize + i * SectionEntrySize, SectionEntrySize);
                ulong offset = BinaryPrimitives.ReadUInt64LittleEndian(entry.Slice(8, 8));
                ulong size = BinaryPrimitives.ReadUInt64LittleEndian(entry.Slice(16, 8));
                if (offset < (ulong)head.Length || offset > (ulong)fileLength || size > (ulong)fileLength - offset
                    || size > int.MaxValue)
                {
                    throw new InvalidDataException($"ZNAS section {i} lies outside the file (truncated?).");
                }
            }
        }

        /// <summary>
        /// BulkIndex の行を確かめる: 種別が既知・InlineOffset の範囲がヘッダの後ろ・ファイルの内側。
        /// 封筒の記録を信じる前に必ず通す(末尾が切れたファイルで古い cook 結果を返さない)。
        /// </summary>
        internal static void ValidateBulkIndex(ReadOnlySpan<byte> bulkIndex, int headerSize, long fileLength)
        {
            if (bulkIndex.Length % DiskChunkSize != 0)
            {
                throw new InvalidDataException("ZNAS BulkIndex size is not a multiple of the row size.");
            }
            for (int row = 0; row < bulkIndex.Length / DiskChunkSize; ++row)
            {
                ReadOnlySpan<byte> chunk = bulkIndex.Slice(row * DiskChunkSize, DiskChunkSize);
                uint kind = BinaryPrimitives.ReadUInt32LittleEndian(chunk);
                if (kind == (uint)BulkChunkKind.ContentHash)
                {
                    continue; // CAS の実体は別ファイル(在るかどうかは cook 側の検査)
                }
                if (kind != (uint)BulkChunkKind.InlineOffset)
                {
                    throw new InvalidDataException($"ZNAS bulk chunk {row} has an unknown kind {kind}.");
                }
                ulong offset = BinaryPrimitives.ReadUInt64LittleEndian(chunk.Slice(16, 8));
                ulong size = BinaryPrimitives.ReadUInt64LittleEndian(chunk.Slice(24, 8));
                if (offset < (ulong)headerSize || offset > (ulong)fileLength || size > (ulong)fileLength - offset
                    || size > int.MaxValue)
                {
                    throw new InvalidDataException($"ZNAS inline bulk chunk {row} lies outside the file (truncated?).");
                }
            }
        }

        internal static bool FindSection(ReadOnlySpan<byte> head, AssetSectionTag tag, out long offset, out long size)
        {
            int count = SectionCount(head);
            for (int i = 0; i < count; ++i)
            {
                ReadOnlySpan<byte> entry = head.Slice(EnvelopeSize + i * SectionEntrySize, SectionEntrySize);
                if ((AssetSectionTag)BinaryPrimitives.ReadUInt32LittleEndian(entry) == tag)
                {
                    offset = (long)BinaryPrimitives.ReadUInt64LittleEndian(entry.Slice(8, 8));
                    size = (long)BinaryPrimitives.ReadUInt64LittleEndian(entry.Slice(16, 8));
                    return true;
                }
            }
            offset = 0;
            size = 0;
            return false;
        }

        private static int SectionCount(ReadOnlySpan<byte> head) =>
            (int)BinaryPrimitives.ReadUInt32LittleEndian(head.Slice(104, 4));

        private static void AppendBulkIndexWithoutInlineOffsets(XxHash128 hash, ReadOnlySpan<byte> bulkIndex)
        {
            Span<byte> row = stackalloc byte[DiskChunkSize];
            for (int i = 0; i < bulkIndex.Length / DiskChunkSize; ++i)
            {
                bulkIndex.Slice(i * DiskChunkSize, DiskChunkSize).CopyTo(row);
                if (BinaryPrimitives.ReadUInt32LittleEndian(row) == (uint)BulkChunkKind.InlineOffset)
                {
                    row.Slice(16, 8).Clear(); // offset はサムネイルの大きさでずれる(長さ・本体は後で流す)
                }
                hash.Append(row);
            }
        }
    }

    /// <summary>
    /// cook の鍵と依存の記録に使う「ソースの識別値」(AssetSystemV2.md §6)。主ソース(<c>BuildStaticKey</c> の <c>src2:</c>)・
    /// パスからの依存の観測(<c>CookDependencyLocator.Observe</c>)・cooker が読んだバイト列からの記録(<c>TryOpenSource</c>)が
    /// **すべてこの関数**を通す(片方だけ別の値だと記録と照合が食い違い毎回 stale になる)。
    /// <list type="bullet">
    /// <item>.znasset で記録あり → 封筒(+ セクション表・BulkIndex)だけを読み、構造を確かめて <see cref="SourceContentHash.Identity"/>。</item>
    /// <item>.znasset で未記録 → 同じ定義でその場で計算(記録後と同じ値)。</item>
    /// <item>.znasset でない → ファイル全体のハッシュ(<see cref="AssetHash.OfFileHex"/>。従来と同じ値)。</item>
    /// </list>
    /// 構造が壊れていれば <see cref="InvalidDataException"/>(<see cref="IOException"/> の派生ではないので、観測側は別に受ける)。
    /// </summary>
    public static class SourceIdentity
    {
        /// <summary>ファイルの識別値。<paramref name="purpose"/> は全体を読んだときの計測 tag(src / dep)。</summary>
        public static string OfFile(string path, string purpose)
        {
            using SafeFileHandle handle = File.OpenHandle(path, FileMode.Open, FileAccess.Read, FileShare.Read);
            long length = RandomAccess.GetLength(handle);
            Span<byte> envelope = stackalloc byte[SourceContentHash.EnvelopeSize];
            int got = ReadAtLeast(handle, envelope, 0);
            if (!SourceContentHash.HasEnvelopeMagic(envelope[..got]))
            {
                EditorTelemetry.CountSourceIdentity("file");
                return AssetHash.OfFileHex(path, purpose);
            }
            int headerSize = SourceContentHash.ReadHeaderSize(envelope[..got], length);
            byte[] head = new byte[headerSize];
            if (ReadAtLeast(handle, head, 0) != headerSize)
            {
                throw new InvalidDataException($"ZNAS header is truncated: {path}");
            }
            SourceContentHash.ValidateDirectory(head, length);
            byte[] bulkIndex = Array.Empty<byte>();
            if (SourceContentHash.FindSection(head, AssetSectionTag.BulkIndex, out long bulkOffset, out long bulkSize))
            {
                bulkIndex = new byte[bulkSize];
                if (ReadAtLeast(handle, bulkIndex, bulkOffset) != bulkSize)
                {
                    throw new InvalidDataException($"ZNAS BulkIndex is truncated: {path}");
                }
            }
            SourceContentHash.ValidateBulkIndex(bulkIndex, headerSize, length);

            Span<byte> hash = stackalloc byte[SourceContentHash.HashSize];
            if (SourceContentHash.TryReadStamped(head, hash))
            {
                EditorTelemetry.CountSourceIdentity("stamped");
                return SourceContentHash.Identity(head, hash);
            }
            if (length > int.MaxValue)
            {
                throw new InvalidDataException($"ZNAS file is too large to hash in memory: {path}");
            }
            byte[] file = new byte[length];
            if (ReadAtLeast(handle, file, 0) != length)
            {
                throw new InvalidDataException($"ZNAS file changed while reading: {path}");
            }
            EditorTelemetry.CountHashedBytes(length, purpose);
            EditorTelemetry.CountSourceIdentity("computed");
            SourceContentHash.Compute(file, hash);
            return SourceContentHash.Identity(file, hash);
        }

        /// <summary>読み済みのバイト列の識別値(<see cref="OfFile"/> と同じファイルなら同じ値)。</summary>
        public static string OfBytes(ReadOnlySpan<byte> bytes)
        {
            if (!SourceContentHash.HasEnvelopeMagic(bytes))
            {
                EditorTelemetry.CountSourceIdentity("file");
                return AssetHash.OfBytesHex(bytes);
            }
            int headerSize = SourceContentHash.ReadHeaderSize(bytes, bytes.Length);
            ReadOnlySpan<byte> head = bytes[..headerSize];
            SourceContentHash.ValidateDirectory(head, bytes.Length);
            ReadOnlySpan<byte> bulkIndex = SourceContentHash.FindSection(head, AssetSectionTag.BulkIndex, out long offset, out long size)
                ? bytes.Slice((int)offset, (int)size) : ReadOnlySpan<byte>.Empty;
            SourceContentHash.ValidateBulkIndex(bulkIndex, headerSize, bytes.Length);
            Span<byte> hash = stackalloc byte[SourceContentHash.HashSize];
            if (SourceContentHash.TryReadStamped(head, hash))
            {
                EditorTelemetry.CountSourceIdentity("stamped");
                return SourceContentHash.Identity(head, hash);
            }
            EditorTelemetry.CountSourceIdentity("computed");
            SourceContentHash.Compute(bytes, hash);
            return SourceContentHash.Identity(head, hash);
        }

        private static int ReadAtLeast(SafeFileHandle handle, Span<byte> buffer, long offset)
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
    }
}
