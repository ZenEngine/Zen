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
        // 1 = v1 Imports / 2 = v1 SoftRefs(廃止・tombstone。ImportMap に統合。番号は再利用しない)
        BulkIndex = 3,
        Debug = 4,
        Payload = 5,

        /// <summary>エディタ用サムネイル(自己記述 blob)。cook で剥がす。ランタイムは読まない。</summary>
        Thumbnail = 6,

        /// <summary>参照表(AssetSystemV2 §4)。v1 の Imports/SoftRefs を RefKind 付き単一表に統合。</summary>
        ImportMap = 7,

        /// <summary>パッケージ内オブジェクト表。単一オブジェクト型は 1 行(subId=0)。</summary>
        ExportMap = 8,

        /// <summary>FieldId タグ付き KV(名前等)。エディタ/依存解析は payload を開かずここで完結する。</summary>
        RegistryMeta = 9,

        /// <summary>サブシステム別 migration 判定 { systemId, version } × n。</summary>
        CustomVersions = 10,

        /// <summary>
        /// BulkIndex 行の名前表([count u32] + count × [len u16][UTF-8 パス])。行番号でなく
        /// **宣言パス(例 "SourceData.Pixels")**で bulk スロットへ束縛する=スロットの追加/削除/
        /// リネームに耐える。無名(旧形式)は「宣言スロットが 1 個なら行 0」の互換束縛。
        /// </summary>
        BulkNames = 11,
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

    /// <summary>
    /// 参照の使われ方(ImportMap 行の byte 21。ビットの組)。ランタイムは依存解決の時点でこれを宣言として受け取る。
    /// C++ <c>zen::AssetRefUsage</c> と同値。
    /// </summary>
    [Flags]
    public enum AssetRefUsage : byte
    {
        None = 0,
        /// <summary>参照先テクスチャの全 mip を GPU で読む(ZNPROPERTY(FullMipResidency))= ロード時点で全 mip の常駐要求を出す。</summary>
        FullMipResidency = 1 << 0,
    }

    /// <summary>ImportMap の 1 行(24B)。参照先と、その参照の意味(RefKind)+期待型+使われ方(Usage)。</summary>
    public readonly record struct AssetImport(AssetId Id, AssetTypeId ExpectedTypeId, AssetRefKind Kind)
    {
        public AssetImport(AssetId id, AssetRefKind kind) : this(id, AssetTypeId.None, kind) { }

        /// <summary>参照の使われ方(既定 None = 宣言なし)。</summary>
        public AssetRefUsage Usage { get; init; }
    }

    /// <summary>ExportMap の 1 行(32B)。パッケージ内オブジェクト。dataOffset/Size は Payload セクション内相対。</summary>
    public readonly record struct AssetExport(
        uint SubId, AssetTypeId TypeId, uint OuterSubId, uint Flags, ulong DataOffset, ulong DataSize);

    /// <summary>CustomVersions の 1 行(8B)。サブシステム別 migration 判定。</summary>
    public readonly record struct AssetCustomVersion(uint SystemId, uint Version);

    /// <summary>アセットファイルのエンベロープ。C++ <c>zen::AssetFileHeader</c> と対。</summary>
    public sealed class AssetFileHeader
    {
        public AssetId AssetId { get; set; }
        public AssetTypeId AssetTypeId { get; set; }

        /// <summary>source=型の SchemaVersion / product(IsProduct)=ProductVersion(レイアウトハッシュ)。</summary>
        public uint SchemaVersion { get; set; }

        /// <summary>cooked product パッケージなら true(flags の Product ビット)。</summary>
        public bool IsProduct { get; set; }

        public ContentHash InputHash { get; set; }
        public ContentHash PayloadHash { get; set; }
        public List<AssetImport> Imports { get; } = new();
        public List<AssetExport> Exports { get; } = new();
        public List<AssetCustomVersion> CustomVersions { get; } = new();

        /// <summary>RegistryMeta セクション(FieldId タグ付き blob)。名前等、payload を開かないブラウズ情報。</summary>
        public byte[]? RegistryMeta { get; set; }

        public List<BulkChunkRef> BulkChunks { get; } = new();

        /// <summary>
        /// <see cref="BulkChunks"/> と同数・同順の宣言パス(BulkNames セクション)。
        /// 空 = 旧形式(無名 bulk)。書き込み時に非空なら数の一致を検証する。
        /// </summary>
        public List<string> BulkNames { get; } = new();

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
        private const uint FormatVersion = 2;      // ZNAS v2(AssetSystemV2 §4)。v1 は読めない(全量 v2 移行済)
        private const int EnvelopeSize = 112;      // sizeof(PackageHeader)
        private const int SectionEntrySize = 32;   // sizeof(SectionEntry)
        private const int DiskChunkSize = 48;      // sizeof(DiskChunkRef)
        private const int GuidSize = 16;
        private const int ImportRowSize = 24;      // { AssetId 16B, expectedTypeId u32, kind u8, usage u8, pad 2B }
        private const int ExportRowSize = 32;      // { subId, typeId, outerSubId, flags, dataOffset u64, dataSize u64 }
        private const int CustomVersionRowSize = 8; // { systemId u32, version u32 }
        private const int MaxSections = 9;         // ImportMap/ExportMap/RegistryMeta/CustomVersions/BulkIndex/BulkNames/Debug/Thumbnail/Payload

        private const uint FlagHasBulk = 1u << 0;
        private const uint FlagProduct = 1u << 1;  // cooked product コンテナ(schemaVersion スロット=ProductVersion)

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

        /// <summary>
        /// エンベロープ+ディレクトリ+各セクションを Stream へ書く(ソース内容ハッシュ入り。<see cref="SourceContentHash"/>)。
        /// inline bulk は書けない(後ろへ呼び手が足すとハッシュから漏れる)= inline bulk の行を持つヘッダは例外。
        /// inline bulk は <see cref="ToBytes(AssetFileHeader, ReadOnlySpan{byte}, IReadOnlyList{byte[]})"/> 系で書く。
        /// </summary>
        public static void Write(Stream stream, AssetFileHeader header, ReadOnlySpan<byte> payload)
        {
            stream.Write(ToBytes(header, payload));
        }

        /// <summary>書き上がったバイト列にソース内容ハッシュと印を入れる(全書き出し口の最後)。</summary>
        private static byte[] Stamped(MemoryStream stream)
        {
            byte[] bytes = stream.ToArray();
            SourceContentHash.Stamp(bytes);
            return bytes;
        }

        private static void ThrowIfInlineBulkRows(AssetFileHeader header)
        {
            foreach (BulkChunkRef chunk in header.BulkChunks)
            {
                if (chunk.Kind == BulkChunkKind.InlineOffset)
                {
                    throw new InvalidOperationException(
                        "inline bulk の行を持つヘッダは Write / ToBytes(header, payload) で書けません(本体が無い)。ToBytes(…, bulk) 系を使ってください。");
                }
            }
        }

        /// <summary>ハッシュを入れる前のバイト列を書く(payload は直書き)。inline bulk は呼び手が直後に足す。</summary>
        private static void WriteUnstamped(Stream stream, AssetFileHeader header, ReadOnlySpan<byte> payload)
        {
            // 1) 存在するセクションを順序付きで列挙
            //    (順序: ImportMap → ExportMap → RegistryMeta → CustomVersions → BulkIndex → BulkNames
            //     → Debug → Thumbnail → Payload)。
            //    Payload は常に最後・常に存在。サイズだけ確定させ、本体は materialize しない。
            byte[]? debugBytes = string.IsNullOrEmpty(header.EditorMetadata) ? null : Encoding.UTF8.GetBytes(header.EditorMetadata);

            Span<AssetSectionTag> tags = stackalloc AssetSectionTag[MaxSections];
            Span<long> sizes = stackalloc long[MaxSections];
            int count = 0;
            if (header.Imports.Count > 0)
            {
                tags[count] = AssetSectionTag.ImportMap;
                sizes[count++] = (long)header.Imports.Count * ImportRowSize;
            }
            if (header.Exports.Count > 0)
            {
                tags[count] = AssetSectionTag.ExportMap;
                sizes[count++] = (long)header.Exports.Count * ExportRowSize;
            }
            byte[]? registryMetaBytes = header.RegistryMeta is { Length: > 0 } ? header.RegistryMeta : null;
            if (registryMetaBytes != null)
            {
                tags[count] = AssetSectionTag.RegistryMeta;
                sizes[count++] = registryMetaBytes.Length;
            }
            if (header.CustomVersions.Count > 0)
            {
                tags[count] = AssetSectionTag.CustomVersions;
                sizes[count++] = (long)header.CustomVersions.Count * CustomVersionRowSize;
            }
            if (header.BulkChunks.Count > 0)
            {
                tags[count] = AssetSectionTag.BulkIndex;
                sizes[count++] = (long)header.BulkChunks.Count * DiskChunkSize;
            }
            byte[]? bulkNamesBytes = null;
            if (header.BulkNames.Count > 0)
            {
                if (header.BulkNames.Count != header.BulkChunks.Count)
                {
                    throw new ArgumentException(
                        $"BulkNames({header.BulkNames.Count})と BulkChunks({header.BulkChunks.Count})の数が一致しません。",
                        nameof(header));
                }
                bulkNamesBytes = EncodeBulkNames(header.BulkNames);
                tags[count] = AssetSectionTag.BulkNames;
                sizes[count++] = bulkNamesBytes.Length;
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

            uint flags = (header.BulkChunks.Count > 0 ? FlagHasBulk : 0u)
                       | (header.IsProduct ? FlagProduct : 0u);
            WriteU32(head, 0, Magic);
            WriteU32(head, 4, FormatVersion);
            WriteU32(head, 8, flags);
            WriteU32(head, 12, (uint)headerSize);
            WriteU64(head, 16, header.AssetId.Low);
            WriteU64(head, 24, header.AssetId.High);
            WriteU32(head, 32, header.AssetTypeId.Value); // wire は u32 4B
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
                WriteImports(stream, header.Imports);
            }
            if (header.Exports.Count > 0)
            {
                WriteExports(stream, header.Exports);
            }
            if (registryMetaBytes != null)
            {
                stream.Write(registryMetaBytes);
            }
            if (header.CustomVersions.Count > 0)
            {
                WriteCustomVersions(stream, header.CustomVersions);
            }
            if (header.BulkChunks.Count > 0)
            {
                WriteChunks(stream, header.BulkChunks);
            }
            if (bulkNamesBytes != null)
            {
                stream.Write(bulkNamesBytes);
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
            ThrowIfInlineBulkRows(header);
            using var stream = new MemoryStream();
            WriteUnstamped(stream, header, payload);
            return Stamped(stream);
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
            WriteUnstamped(stream, header, payload); // envelope..Payload(props)
            foreach (byte[] chunk in bulk)
            {
                stream.Write(chunk, 0, chunk.Length); // 末尾に bulk
            }
            return Stamped(stream);
        }

        /// <summary>props 無し・単一 bulk(エンコード済み画像など)を埋め込む簡易版。</summary>
        public static byte[] ToBytesWithInlineBulk(AssetFileHeader header, ReadOnlySpan<byte> payload) =>
            ToBytes(header, ReadOnlySpan<byte>.Empty, new[] { payload.ToArray() });

        /// <summary>
        /// bulk チャンク 1 本の書き込み指定。<see cref="ContentAddressed"/> = true のチャンクはファイルへ
        /// 連結せず CAS(<see cref="AssetCas"/>)へ置き、行は ContentHash 参照になる(共有・重複排除対象)。
        /// </summary>
        public readonly record struct BulkChunkData(byte[] Bytes, bool ContentAddressed);

        /// <summary>
        /// <see cref="ToBytes(AssetFileHeader, ReadOnlySpan{byte}, IReadOnlyList{byte[]})"/> の CAS 対応版。
        /// ContentAddressed 指定のチャンクは <paramref name="casDirectory"/>/cas/ へ write-if-absent で置かれ、
        /// 行は <see cref="BulkChunkKind.ContentHash"/> になる(ファイル内へは連結しない)。インライン指定は従来どおり。
        /// <paramref name="casDirectory"/> は**このファイルを最終的に置くディレクトリ**を渡すこと
        /// (読み手はファイルからの相対で cas/ を解決する。atomic publish の temp が同ディレクトリ内なら一致する)。
        /// </summary>
        public static byte[] ToBytes(
            AssetFileHeader header, ReadOnlySpan<byte> payload, IReadOnlyList<BulkChunkData> bulk, string casDirectory)
        {
            header.BulkChunks.Clear();
            for (int i = 0; i < bulk.Count; i++)
            {
                header.BulkChunks.Add(new BulkChunkRef()); // count を確定(BulkIndex セクションのサイズ計算用)
            }

            long offset = CalculatePayloadOffset(header) + payload.Length; // Payload(props)直後からインライン bulk
            for (int i = 0; i < bulk.Count; i++)
            {
                if (bulk[i].ContentAddressed)
                {
                    header.BulkChunks[i] = new BulkChunkRef
                    {
                        Kind = BulkChunkKind.ContentHash,
                        Codec = AssetCodec.None,
                        RawSize = (ulong)bulk[i].Bytes.LongLength,
                        Hash = AssetCas.Store(casDirectory, bulk[i].Bytes),
                    };
                }
                else
                {
                    header.BulkChunks[i] = new BulkChunkRef
                    {
                        Kind = BulkChunkKind.InlineOffset,
                        Codec = AssetCodec.None,
                        RawSize = (ulong)bulk[i].Bytes.LongLength,
                        Size = (ulong)bulk[i].Bytes.LongLength,
                        Offset = (ulong)offset,
                    };
                    offset += bulk[i].Bytes.LongLength;
                }
            }

            using var stream = new MemoryStream();
            WriteUnstamped(stream, header, payload);     // envelope..Payload(props)
            foreach (BulkChunkData chunk in bulk)
            {
                if (!chunk.ContentAddressed)
                {
                    stream.Write(chunk.Bytes, 0, chunk.Bytes.Length); // インラインだけ末尾へ連結
                }
            }
            return Stamped(stream);
        }

        /// <summary>
        /// **ヘッダだけ**差し替えたファイル全体を組み直す(payload/bulk はバイト保存=native opaque でも安全)。
        /// 用途: import 後の ImportMap/RegistryMeta 追記(例: StaticMesh の slot マテリアル)。
        /// 呼び出し側は <see cref="TryReadHeader"/> で得た header の Imports/RegistryMeta 等を書き換えて渡す。
        /// bulk の格納バイト列(コーデック込み)をそのまま運び、オフセットだけ再計算する。
        /// ContentHash(CAS)参照の bulk は行をそのまま運ぶ(ファイル内バイト無し・cas/ はファイルからの
        /// 相対解決なので、組み直したファイルを**同じディレクトリ**へ置く限り安全)。
        /// </summary>
        public static byte[] RebuildWithHeader(string path, AssetFileHeader header) =>
            RebuildWithHeader(path, header, ReadPayload(path, header));

        /// <summary>
        /// <see cref="RebuildWithHeader(string, AssetFileHeader)"/> の payload 差し替え版。参照の付け替え
        /// (<see cref="AssetReferenceRewriter"/>)のように payload のバイト列だけを書き換え、bulk/Thumbnail は
        /// 元ファイルからバイト保存で運ぶ経路が使う。
        /// </summary>
        public static byte[] RebuildWithHeader(string path, AssetFileHeader header, byte[] payload)
        {

            // Thumbnail は遅延読み(TryReadHeader は位置のみ記録)のため、明示的に運ばないと落ちる。
            if (header.Thumbnail == null && header.ThumbnailLength > 0)
            {
                header.Thumbnail = ReadThumbnail(path, header);
            }

            var storedChunks = new List<(BulkChunkRef Original, byte[]? Bytes)>(header.BulkChunks.Count);
            foreach (BulkChunkRef chunk in header.BulkChunks)
            {
                if (chunk.Kind == BulkChunkKind.ContentHash)
                {
                    // CAS 参照はファイル内バイトを持たない自己完結行(Hash/RawSize)。行ごと保存して運ぶ
                    // (旧: 非対応で throw → マテリアル再クックの envelope 転写が CAS DXIL で全滅していた)。
                    storedChunks.Add((chunk, null));
                    continue;
                }
                if (chunk.Kind != BulkChunkKind.InlineOffset)
                {
                    throw new NotSupportedException(
                        $"RebuildWithHeader は InlineOffset / ContentHash の bulk のみ対応です: {chunk.Kind}");
                }
                storedChunks.Add((chunk, ReadBulkChunk(path, chunk))); // 格納バイト列(デコードしない)
            }

            // ToBytes(bulk) は Codec/RawSize を上書きするため使わず、同じレイアウトを元 ChunkRef 保存で組む。
            header.BulkChunks.Clear();
            for (int i = 0; i < storedChunks.Count; i++)
            {
                header.BulkChunks.Add(new BulkChunkRef()); // count 確定(BulkIndex サイズ計算用)
            }
            long offset = CalculatePayloadOffset(header) + payload.Length;
            for (int i = 0; i < storedChunks.Count; i++)
            {
                (BulkChunkRef original, byte[]? bytes) = storedChunks[i];
                if (bytes == null)
                {
                    header.BulkChunks[i] = original; // ContentHash: 行不変(オフセット概念なし)
                    continue;
                }
                header.BulkChunks[i] = original with { Offset = (ulong)offset, Size = (ulong)bytes.LongLength };
                offset += bytes.LongLength;
            }

            using var stream = new MemoryStream();
            WriteUnstamped(stream, header, payload);
            foreach ((_, byte[]? bytes) in storedChunks)
            {
                if (bytes != null)
                {
                    stream.Write(bytes, 0, bytes.Length);
                }
            }
            return Stamped(stream);
        }

        /// <summary>
        /// Thumbnail セクションだけ差し替えたファイルを組み直して**アトミックに**書き戻す
        /// (payload/bulk はバイト保存 = native opaque でも安全。envelope の inputHash/payloadHash は
        /// 不変なので cook の鮮度判定にも影響しない)。ランタイム描画のサムネイル(メッシュ/Prefab/
        /// マテリアル)を後書きする経路。ContentHash(CAS)bulk も行保存で対応(同ディレクトリ書き戻し前提)。
        /// </summary>
        public static bool ReplaceThumbnail(string path, byte[] thumbnail)
        {
            if (!TryReadHeader(path, out AssetFileHeader header))
            {
                return false;
            }
            string temp = path + ".thumb.tmp";
            try
            {
                header.Thumbnail = thumbnail; // 明示指定 = RebuildWithHeader は旧サムネを読まない
                byte[] bytes = RebuildWithHeader(path, header);
                File.WriteAllBytes(temp, bytes);
                File.Move(temp, path, overwrite: true);
                return true;
            }
            catch (NotSupportedException)
            {
                return false; // ContentHash bulk(将来の CAS)は loose 書き戻し対象外
            }
            finally
            {
                // Move 失敗(並行リーダー・別ボリューム等)で .thumb.tmp を孤児にしない。
                // 成功時は Move 済みで存在しない。掃除自体の失敗は無視(次回上書きされる)。
                if (File.Exists(temp))
                {
                    try { File.Delete(temp); } catch (IOException) { } catch (UnauthorizedAccessException) { }
                }
            }
        }

        /// <summary>envelope の assetGuid(offset 16, 16B)だけを書き換える(identity 付け替え。payload/bulk 不変)。</summary>
        public static void PatchAssetId(byte[] envelopeBytes, AssetId id)
        {
            if (envelopeBytes.Length < 32 || BitConverter.ToUInt32(envelopeBytes, 0) != 0x53414E5Au) // 'ZNAS'
            {
                throw new InvalidDataException("Not a ZNAS envelope; cannot patch AssetId.");
            }
            BitConverter.TryWriteBytes(envelopeBytes.AsSpan(16, 8), id.Low);
            BitConverter.TryWriteBytes(envelopeBytes.AsSpan(24, 8), id.High);
        }

        /// <summary>
        /// EditorMetadata(封筒の編集用 JSON。取り込み記録など)だけ差し替えたファイルを組み直して
        /// **アトミックに**書き戻す。<see cref="ReplaceThumbnail"/> と同じく payload/bulk はバイト保存なので
        /// native-opaque(ツール産の Skeleton/AnimClip 等)にも安全。inputHash/payloadHash は不変。
        /// </summary>
        public static bool ReplaceEditorMetadata(string path, string? editorMetadata)
        {
            if (!TryReadHeader(path, out AssetFileHeader header))
            {
                return false;
            }
            if (string.Equals(header.EditorMetadata, editorMetadata, StringComparison.Ordinal))
            {
                return true; // 同値 = 書き直さない(ファイルのタイムスタンプ/監視を無駄に揺らさない)
            }
            string temp = path + ".meta.tmp";
            try
            {
                header.EditorMetadata = editorMetadata;
                byte[] bytes = RebuildWithHeader(path, header);
                File.WriteAllBytes(temp, bytes);
                File.Move(temp, path, overwrite: true);
                return true;
            }
            catch (NotSupportedException)
            {
                return false;
            }
            finally
            {
                if (File.Exists(temp))
                {
                    try { File.Delete(temp); } catch (IOException) { } catch (UnauthorizedAccessException) { }
                }
            }
        }

        /// <summary>
        /// payload がタグ付き('ZTFS')= C# で round-trip 可能かを先頭 4B で判定する。
        /// false = native writer(Fbx2Asset 等)の opaque payload(C# 再保存は payload/bulk を破壊する)。
        /// </summary>
        public static bool PayloadLooksTagged(string path, AssetFileHeader header)
        {
            if (header.PayloadLength == 0)
            {
                return true; // 空 payload は安全に再保存できる(プロパティ既定のアセット)
            }
            if (header.PayloadLength < 4)
            {
                return false;
            }
            Span<byte> magic = stackalloc byte[4];
            using SafeFileHandle handle = File.OpenHandle(path, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete);
            if (ReadAt(handle, magic, header.PayloadOffset) != 4)
            {
                return false;
            }
            uint value = BinaryPrimitives.ReadUInt32LittleEndian(magic);
            return value == 0x5346545Au; // 'ZTFS'
        }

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

        /// <summary>
        /// 全 bulk チャンクが現在のディスク状態で解決可能か(ContentHash 参照 = CAS ファイルの存在+サイズ照合)。
        /// cook-on-resolve の鮮度判定で使う: product 本体が新しくても cas/ が消されていれば stale 扱いにして
        /// 再 cook させる(write-if-absent なので再 cook が欠けた blob だけを復元する)。
        /// </summary>
        public static bool BulkChunksResolvable(string path, AssetFileHeader header)
        {
            foreach (BulkChunkRef chunk in header.BulkChunks)
            {
                if (chunk.Kind != BulkChunkKind.ContentHash)
                {
                    continue; // インラインはファイル本体と同居(TryReadHeader が通っていれば十分)
                }
                if (chunk.RawSize == 0)
                {
                    continue; // 空チャンクは blob を持たない(C++ StoreAssetCasChunk / ReadAssetBulkChunk と同じ約束)
                }
                var info = new FileInfo(AssetCas.ResolvePath(path, chunk.Hash));
                if (!info.Exists || (ulong)info.Length != chunk.RawSize)
                {
                    return false;
                }
            }
            return true;
        }

        public static byte[] ReadBulkChunk(string path, BulkChunkRef chunk)
        {
            if (chunk.Kind == BulkChunkKind.ContentHash)
            {
                if (chunk.RawSize == 0)
                {
                    return Array.Empty<byte>(); // 空チャンクは blob を持たない(C++ と同じ約束)
                }
                // CAS 参照: product と同ディレクトリの cas/<hash>.bin(AssetCas 規約。C++ 読み手と同一)。
                string casPath = AssetCas.ResolvePath(path, chunk.Hash);
                byte[] casBytes = File.ReadAllBytes(casPath);
                if ((ulong)casBytes.LongLength != chunk.RawSize)
                {
                    throw new InvalidDataException(
                        $"CAS チャンクのサイズが宣言と一致しません: {casPath}({casBytes.LongLength} != {chunk.RawSize})");
                }
                return casBytes;
            }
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
                bodySize += (long)header.Imports.Count * ImportRowSize;
            }
            if (header.Exports.Count > 0)
            {
                sectionCount++;
                bodySize += (long)header.Exports.Count * ExportRowSize;
            }
            if (header.RegistryMeta is { Length: > 0 } meta)
            {
                sectionCount++;
                bodySize += meta.Length;
            }
            if (header.CustomVersions.Count > 0)
            {
                sectionCount++;
                bodySize += (long)header.CustomVersions.Count * CustomVersionRowSize;
            }
            if (header.BulkChunks.Count > 0)
            {
                sectionCount++;
                bodySize += (long)header.BulkChunks.Count * DiskChunkSize;
            }
            if (header.BulkNames.Count > 0)
            {
                sectionCount++;
                bodySize += BulkNamesSize(header.BulkNames);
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
                    switch ((uint)tag)
                    {
                        case (uint)AssetSectionTag.ImportMap: ok = ParseImports(body, header.Imports); break;
                        case (uint)AssetSectionTag.ExportMap: ok = ParseExports(body, header.Exports); break;
                        case (uint)AssetSectionTag.RegistryMeta: header.RegistryMeta = body.ToArray(); break;
                        case (uint)AssetSectionTag.CustomVersions: ok = ParseCustomVersions(body, header.CustomVersions); break;
                        case (uint)AssetSectionTag.BulkIndex: ok = ParseChunks(body, header.BulkChunks); break;
                        case (uint)AssetSectionTag.BulkNames: ok = ParseBulkNames(body, header.BulkNames); break;
                        case (uint)AssetSectionTag.Debug: header.EditorMetadata = Encoding.UTF8.GetString(body); break;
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

        private static bool TryValidateEnvelope(
            ReadOnlySpan<byte> head, long fileSize, out int sectionCount, out int headerSize)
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
            header.IsProduct = (BinaryPrimitives.ReadUInt32LittleEndian(head.Slice(8, 4)) & FlagProduct) != 0;
            header.AssetId = new AssetId(
                BinaryPrimitives.ReadUInt64LittleEndian(head.Slice(16, 8)),
                BinaryPrimitives.ReadUInt64LittleEndian(head.Slice(24, 8)));
            header.AssetTypeId = new AssetTypeId(BinaryPrimitives.ReadUInt32LittleEndian(head.Slice(32, 4)));
            header.SchemaVersion = BinaryPrimitives.ReadUInt32LittleEndian(head.Slice(36, 4));
            header.InputHash = new ContentHash(head.Slice(40, ContentHash.Size));
            header.PayloadHash = new ContentHash(head.Slice(72, ContentHash.Size));
        }

        private static bool IsKnownTag(AssetSectionTag tag) =>
            tag is AssetSectionTag.BulkIndex or AssetSectionTag.BulkNames or AssetSectionTag.Debug
                or AssetSectionTag.Payload or AssetSectionTag.Thumbnail
                or AssetSectionTag.ImportMap or AssetSectionTag.ExportMap
                or AssetSectionTag.RegistryMeta or AssetSectionTag.CustomVersions;

        /// <summary>BulkNames セクションのサイズ(<see cref="EncodeBulkNames"/> と同じレイアウト計算)。</summary>
        private static long BulkNamesSize(IReadOnlyList<string> names)
        {
            long size = 4;
            foreach (string name in names)
            {
                size += 2 + Encoding.UTF8.GetByteCount(name);
            }
            return size;
        }

        /// <summary>BulkNames セクションの符号化: [count u32] + count × [len u16][UTF-8]。</summary>
        private static byte[] EncodeBulkNames(IReadOnlyList<string> names)
        {
            using var stream = new MemoryStream();
            Span<byte> scratch = stackalloc byte[4];
            BinaryPrimitives.WriteUInt32LittleEndian(scratch, (uint)names.Count);
            stream.Write(scratch);
            foreach (string name in names)
            {
                byte[] utf8 = Encoding.UTF8.GetBytes(name);
                if (utf8.Length > ushort.MaxValue)
                {
                    throw new ArgumentException($"bulk 名が長すぎます: {name}");
                }
                BinaryPrimitives.WriteUInt16LittleEndian(scratch, (ushort)utf8.Length);
                stream.Write(scratch[..2]);
                stream.Write(utf8);
            }
            return stream.ToArray();
        }

        private static bool ParseBulkNames(ReadOnlySpan<byte> body, List<string> output)
        {
            output.Clear();
            if (body.Length < 4)
            {
                return false;
            }
            uint count = BinaryPrimitives.ReadUInt32LittleEndian(body);
            int at = 4;
            for (uint i = 0; i < count; ++i)
            {
                if (body.Length - at < 2)
                {
                    return false;
                }
                int length = BinaryPrimitives.ReadUInt16LittleEndian(body.Slice(at, 2));
                at += 2;
                if (body.Length - at < length)
                {
                    return false;
                }
                output.Add(Encoding.UTF8.GetString(body.Slice(at, length)));
                at += length;
            }
            return at == body.Length;
        }

        private static bool ParseImports(ReadOnlySpan<byte> body, List<AssetImport> output)
        {
            if (body.Length % ImportRowSize != 0)
            {
                return false;
            }
            output.Clear();
            int count = body.Length / ImportRowSize;
            for (int i = 0; i < count; ++i)
            {
                ReadOnlySpan<byte> d = body.Slice(i * ImportRowSize, ImportRowSize);
                output.Add(new AssetImport(
                    new AssetId(
                        BinaryPrimitives.ReadUInt64LittleEndian(d),
                        BinaryPrimitives.ReadUInt64LittleEndian(d.Slice(8, 8))),
                    new AssetTypeId(BinaryPrimitives.ReadUInt32LittleEndian(d.Slice(16, 4))),
                    (AssetRefKind)d[20]) { Usage = (AssetRefUsage)d[21] });
            }
            return true;
        }

        private static bool ParseExports(ReadOnlySpan<byte> body, List<AssetExport> output)
        {
            if (body.Length % ExportRowSize != 0)
            {
                return false;
            }
            output.Clear();
            int count = body.Length / ExportRowSize;
            for (int i = 0; i < count; ++i)
            {
                ReadOnlySpan<byte> d = body.Slice(i * ExportRowSize, ExportRowSize);
                output.Add(new AssetExport(
                    BinaryPrimitives.ReadUInt32LittleEndian(d),
                    new AssetTypeId(BinaryPrimitives.ReadUInt32LittleEndian(d.Slice(4, 4))),
                    BinaryPrimitives.ReadUInt32LittleEndian(d.Slice(8, 4)),
                    BinaryPrimitives.ReadUInt32LittleEndian(d.Slice(12, 4)),
                    BinaryPrimitives.ReadUInt64LittleEndian(d.Slice(16, 8)),
                    BinaryPrimitives.ReadUInt64LittleEndian(d.Slice(24, 8))));
            }
            return true;
        }

        private static bool ParseCustomVersions(ReadOnlySpan<byte> body, List<AssetCustomVersion> output)
        {
            if (body.Length % CustomVersionRowSize != 0)
            {
                return false;
            }
            output.Clear();
            int count = body.Length / CustomVersionRowSize;
            for (int i = 0; i < count; ++i)
            {
                ReadOnlySpan<byte> d = body.Slice(i * CustomVersionRowSize, CustomVersionRowSize);
                output.Add(new AssetCustomVersion(
                    BinaryPrimitives.ReadUInt32LittleEndian(d),
                    BinaryPrimitives.ReadUInt32LittleEndian(d.Slice(4, 4))));
            }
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

        private static void WriteImports(Stream stream, List<AssetImport> imports)
        {
            Span<byte> buffer = stackalloc byte[ImportRowSize];
            foreach (AssetImport import in imports)
            {
                buffer.Clear();
                WriteU64(buffer, 0, import.Id.Low);
                WriteU64(buffer, 8, import.Id.High);
                WriteU32(buffer, 16, import.ExpectedTypeId.Value);
                buffer[20] = (byte)import.Kind;
                buffer[21] = (byte)import.Usage;
                stream.Write(buffer);
            }
        }

        private static void WriteExports(Stream stream, List<AssetExport> exports)
        {
            Span<byte> buffer = stackalloc byte[ExportRowSize];
            foreach (AssetExport export in exports)
            {
                WriteU32(buffer, 0, export.SubId);
                WriteU32(buffer, 4, export.TypeId.Value);
                WriteU32(buffer, 8, export.OuterSubId);
                WriteU32(buffer, 12, export.Flags);
                WriteU64(buffer, 16, export.DataOffset);
                WriteU64(buffer, 24, export.DataSize);
                stream.Write(buffer);
            }
        }

        private static void WriteCustomVersions(Stream stream, List<AssetCustomVersion> versions)
        {
            Span<byte> buffer = stackalloc byte[CustomVersionRowSize];
            foreach (AssetCustomVersion version in versions)
            {
                WriteU32(buffer, 0, version.SystemId);
                WriteU32(buffer, 4, version.Version);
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
