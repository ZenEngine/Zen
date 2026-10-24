using System.IO.Compression;
using System.Security.Cryptography;
using System.Text;
using ZenEditor.PakExplorer.Archive;

namespace ZenEditor.PakExplorer.UnrealPak;

/// <summary>
/// UE .pak の読み口(v1〜v11)。footer → index → エントリ表の順で読む。
/// 暗号化(index/エントリ)は鍵を持たないため検出して例外にする。frozen index(v9 のメモリイメージ形)は未対応。
/// スレッド: <see cref="ReadEntryData"/> は内部でロックを取るので複数スレッドから呼んでよい。
/// </summary>
public sealed class PakReader : IDisposable
{
    private readonly FileStream _stream;
    private readonly object _ioLock = new();

    public PakInfo Info { get; }
    public PakIndex Index { get; }
    public string FilePath { get; }
    public long FileLength => _stream.Length;

    private PakReader(string path, FileStream stream, PakInfo info, PakIndex index)
    {
        FilePath = path;
        _stream = stream;
        Info = info;
        Index = index;
    }

    public static PakReader Open(string path)
    {
        var stream = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.Read, 1 << 16, FileOptions.RandomAccess);
        try
        {
            PakInfo info = ReadInfo(stream);
            PakIndex index = ReadIndex(stream, info);
            return new PakReader(path, stream, info, index);
        }
        catch
        {
            stream.Dispose();
            throw;
        }
    }

    public void Dispose() => _stream.Dispose();

    // ---- footer ----

    /// <summary>
    /// footer はバージョンで長さが違うので、新しい順に「その版の長さ」で末尾を読み magic とバージョンが
    /// 一致するものを採る(v8 は 4/5 スロットの両方)。
    /// </summary>
    internal static PakInfo ReadInfo(Stream stream)
    {
        var candidates = new List<(PakVersion Version, int Slots)>();
        for (int v = (int)PakVersion.Latest; v >= (int)PakVersion.Initial; --v)
        {
            candidates.Add(((PakVersion)v, PakFormat.MaxCompressionMethods));
            if (v == (int)PakVersion.FNameBasedCompressionMethod)
            {
                candidates.Add(((PakVersion)v, PakFormat.LegacyMaxCompressionMethods));
            }
        }

        foreach ((PakVersion version, int slots) in candidates)
        {
            int size = PakFormat.GetFooterSize(version, slots);
            if (stream.Length < size)
            {
                continue;
            }
            byte[] buffer = new byte[size];
            stream.Position = stream.Length - size;
            stream.ReadExactly(buffer);
            PakInfo? info = TryParseInfo(buffer, version, slots);
            if (info is not null)
            {
                return info;
            }
        }

        throw new ArchiveFormatException("Not a UE pak file: footer magic (0x5A6F12E1) not found for any known version (1-11).");
    }

    private static PakInfo? TryParseInfo(ReadOnlySpan<byte> buffer, PakVersion assumed, int slots)
    {
        var reader = new SpanReader(buffer);
        string keyGuid = new string('0', 32);
        if (assumed >= PakVersion.EncryptionKeyGuid)
        {
            keyGuid = reader.ReadFGuid();
        }
        bool encryptedIndex = reader.ReadByte() != 0;
        uint magic = reader.ReadUInt32();
        if (magic != PakFormat.Magic)
        {
            return null;
        }
        int version = reader.ReadInt32();
        if (version != (int)assumed)
        {
            return null;
        }
        long indexOffset = reader.ReadInt64();
        long indexSize = reader.ReadInt64();
        byte[] indexHash = reader.ReadBytes(PakFormat.Sha1Size).ToArray();
        bool frozen = false;
        if (assumed == PakVersion.FrozenIndex)
        {
            frozen = reader.ReadByte() != 0;
        }
        var methods = new List<string> { "None" };
        if (assumed >= PakVersion.FNameBasedCompressionMethod)
        {
            for (int i = 0; i < slots; ++i)
            {
                ReadOnlySpan<byte> name = reader.ReadBytes(PakFormat.CompressionMethodNameLength);
                int nul = name.IndexOf((byte)0);
                if (nul < 0)
                {
                    nul = name.Length;
                }
                if (nul > 0)
                {
                    methods.Add(Encoding.ASCII.GetString(name[..nul]));
                }
            }
        }
        if (indexOffset < 0 || indexSize < 0)
        {
            return null;
        }
        return new PakInfo
        {
            EncryptionKeyGuid = keyGuid,
            IsIndexEncrypted = encryptedIndex,
            Version = assumed,
            IndexOffset = indexOffset,
            IndexSize = indexSize,
            IndexHash = indexHash,
            IsIndexFrozen = frozen,
            CompressionMethods = methods,
            FooterSize = buffer.Length,
            CompressionMethodSlots = slots,
        };
    }

    // ---- index ----

    internal static PakIndex ReadIndex(Stream stream, PakInfo info)
    {
        if (info.IsIndexEncrypted)
        {
            throw new ArchiveReadException(
                $"The pak index is AES-encrypted (key guid {info.EncryptionKeyGuid}). This viewer has no key support yet.");
        }
        if (info.IsIndexFrozen)
        {
            throw new ArchiveFormatException("Frozen index (pak v9 memory-image layout) is not supported.");
        }
        if (info.IndexOffset + info.IndexSize > stream.Length - info.FooterSize || info.IndexSize > int.MaxValue)
        {
            throw new ArchiveFormatException($"Index range [{info.IndexOffset}, +{info.IndexSize}) is outside the file.");
        }

        byte[] primary = ReadAt(stream, info.IndexOffset, (int)info.IndexSize);
        bool hashMatches = SHA1.HashData(primary).AsSpan().SequenceEqual(info.IndexHash);

        return info.Version >= PakVersion.PathHashIndex
            ? ReadModernIndex(stream, info, primary, hashMatches)
            : ReadLegacyIndex(info, primary, hashMatches);
    }

    private static byte[] ReadAt(Stream stream, long offset, int size)
    {
        byte[] buffer = new byte[size];
        stream.Position = offset;
        stream.ReadExactly(buffer);
        return buffer;
    }

    /// <summary>v1〜v9: MountPoint + 件数 + {相対パス, FPakEntry} の並び。</summary>
    private static PakIndex ReadLegacyIndex(PakInfo info, byte[] primary, bool hashMatches)
    {
        var reader = new SpanReader(primary);
        string mountPoint = PakFormat.ReadFString(ref reader);
        int count = reader.ReadInt32();
        if (count < 0)
        {
            throw new ArchiveFormatException($"Negative entry count {count}.");
        }
        var entries = new List<PakEntry>(count);
        for (int i = 0; i < count; ++i)
        {
            string relativePath = PakFormat.ReadFString(ref reader);
            entries.Add(ReadFullEntry(ref reader, info.Version, relativePath));
        }
        return new PakIndex
        {
            MountPoint = mountPoint,
            Entries = entries,
            IndexHashMatches = hashMatches,
        };
    }

    /// <summary>
    /// v10+: primary index(MountPoint/件数/seed/二次索引の位置/ビット詰めエントリ/非詰めエントリ)+
    /// 二次索引(PathHashIndex と FullDirectoryIndex。ディレクトリ→{ファイル名→エントリ位置})。
    /// パス名は FullDirectoryIndex を優先し、無ければ PathHashIndex 直後の pruned directory index を使う。
    /// </summary>
    private static PakIndex ReadModernIndex(Stream stream, PakInfo info, byte[] primary, bool hashMatches)
    {
        var reader = new SpanReader(primary);
        string mountPoint = PakFormat.ReadFString(ref reader);
        int entryCount = reader.ReadInt32();
        ulong seed = reader.ReadUInt64();

        bool hasPathHash = reader.ReadBool32();
        long pathHashOffset = -1;
        long pathHashSize = 0;
        if (hasPathHash)
        {
            pathHashOffset = reader.ReadInt64();
            pathHashSize = reader.ReadInt64();
            reader.ReadBytes(PakFormat.Sha1Size);
        }
        bool hasFullDirectory = reader.ReadBool32();
        long fullDirectoryOffset = -1;
        long fullDirectorySize = 0;
        if (hasFullDirectory)
        {
            fullDirectoryOffset = reader.ReadInt64();
            fullDirectorySize = reader.ReadInt64();
            reader.ReadBytes(PakFormat.Sha1Size);
        }

        int encodedSize = reader.ReadInt32();
        if (encodedSize < 0)
        {
            throw new ArchiveFormatException($"Negative encoded entry buffer size {encodedSize}.");
        }
        byte[] encoded = reader.ReadBytes(encodedSize).ToArray();

        int fullCount = reader.ReadInt32();
        if (fullCount < 0)
        {
            throw new ArchiveFormatException($"Negative full entry count {fullCount}.");
        }
        var fullEntries = new List<PakEntry>(fullCount);
        for (int i = 0; i < fullCount; ++i)
        {
            fullEntries.Add(ReadFullEntry(ref reader, info.Version, relativePath: string.Empty));
        }

        // ディレクトリ索引を読む。
        List<(string Directory, string File, int Location)> names;
        if (hasFullDirectory)
        {
            byte[] blob = ReadSecondary(stream, info, fullDirectoryOffset, fullDirectorySize, "FullDirectoryIndex");
            var dirReader = new SpanReader(blob);
            names = ReadDirectoryIndex(ref dirReader);
        }
        else if (hasPathHash)
        {
            byte[] blob = ReadSecondary(stream, info, pathHashOffset, pathHashSize, "PathHashIndex");
            var hashReader = new SpanReader(blob);
            int hashCount = hashReader.ReadInt32();
            if (hashCount < 0)
            {
                throw new ArchiveFormatException($"Negative path hash count {hashCount}.");
            }
            hashReader.ReadBytes(hashCount * 12);
            names = ReadDirectoryIndex(ref hashReader);
        }
        else
        {
            throw new ArchiveFormatException("Pak index has neither a full directory index nor a path hash index.");
        }

        var entries = new List<PakEntry>(names.Count);
        int encodedCount = 0;
        foreach ((string directory, string file, int location) in names)
        {
            string relativePath = (directory == "/" ? string.Empty : directory.TrimStart('/')) + file;
            if (location == int.MinValue)
            {
                // 削除レコード(FPakEntryLocation::Invalid)。
                entries.Add(new PakEntry
                {
                    RelativePath = relativePath,
                    Offset = 0,
                    Size = 0,
                    UncompressedSize = 0,
                    CompressionMethodIndex = 0,
                    Flags = PakEntryFlags.Deleted,
                    HeaderSize = 0,
                });
            }
            else if (location >= 0)
            {
                entries.Add(DecodeEntry(encoded, location, info.Version, relativePath));
                ++encodedCount;
            }
            else
            {
                int listIndex = -(location + 1);
                if (listIndex >= fullEntries.Count)
                {
                    throw new ArchiveFormatException($"Entry list index {listIndex} out of range ({fullEntries.Count}) for '{relativePath}'.");
                }
                PakEntry source = fullEntries[listIndex];
                entries.Add(new PakEntry
                {
                    RelativePath = relativePath,
                    Offset = source.Offset,
                    Size = source.Size,
                    UncompressedSize = source.UncompressedSize,
                    CompressionMethodIndex = source.CompressionMethodIndex,
                    Hash = source.Hash,
                    Flags = source.Flags,
                    CompressionBlockSize = source.CompressionBlockSize,
                    Blocks = source.Blocks,
                    HeaderSize = source.HeaderSize,
                });
            }
        }

        return new PakIndex
        {
            MountPoint = mountPoint,
            Entries = entries,
            HasPathHashIndex = hasPathHash,
            HasFullDirectoryIndex = hasFullDirectory,
            PathHashSeed = seed,
            EncodedEntryCount = encodedCount,
            IndexHashMatches = hashMatches && entryCount == entries.Count,
        };
    }

    private static byte[] ReadSecondary(Stream stream, PakInfo info, long offset, long size, string label)
    {
        if (offset < 0 || size < 0 || size > int.MaxValue || offset + size > stream.Length - info.FooterSize)
        {
            throw new ArchiveFormatException($"{label} range [{offset}, +{size}) is outside the file.");
        }
        return ReadAt(stream, offset, (int)size);
    }

    /// <summary>TMap&lt;FString, TMap&lt;FString, int32&gt;&gt;: ディレクトリ("/" or "Sub/Dir/")→ ファイル名 → 位置。</summary>
    private static List<(string Directory, string File, int Location)> ReadDirectoryIndex(ref SpanReader reader)
    {
        int directoryCount = reader.ReadInt32();
        if (directoryCount < 0)
        {
            throw new ArchiveFormatException($"Negative directory count {directoryCount}.");
        }
        var result = new List<(string, string, int)>();
        for (int d = 0; d < directoryCount; ++d)
        {
            string directory = PakFormat.ReadFString(ref reader);
            int fileCount = reader.ReadInt32();
            if (fileCount < 0)
            {
                throw new ArchiveFormatException($"Negative file count {fileCount} in '{directory}'.");
            }
            for (int f = 0; f < fileCount; ++f)
            {
                string file = PakFormat.ReadFString(ref reader);
                int location = reader.ReadInt32();
                result.Add((directory, file, location));
            }
        }
        return result;
    }

    /// <summary>FPakEntry の完全形(旧 index と v10+ の非詰めリストが共用)。ブロックは絶対オフセットへ正規化。</summary>
    internal static PakEntry ReadFullEntry(ref SpanReader reader, PakVersion version, string relativePath)
    {
        long offset = reader.ReadInt64();
        long size = reader.ReadInt64();
        long uncompressedSize = reader.ReadInt64();
        int methodIndex;
        if (version < PakVersion.FNameBasedCompressionMethod)
        {
            // 旧 ECompressionFlags(ビット): 1=Zlib 2=Gzip 4=Custom。名前表は footer に無いので固定の並びへ写像。
            int legacy = reader.ReadInt32();
            methodIndex = legacy == 0 ? 0 : (legacy & 1) != 0 ? 1 : (legacy & 2) != 0 ? 2 : (legacy & 4) != 0 ? 3 : 0;
        }
        else
        {
            methodIndex = reader.ReadInt32();
        }
        if (version < PakVersion.NoTimestamps)
        {
            reader.ReadInt64();
        }
        byte[] hash = reader.ReadBytes(PakFormat.Sha1Size).ToArray();

        var blocks = new List<PakCompressedBlock>();
        PakEntryFlags flags = PakEntryFlags.None;
        uint blockSize = 0;
        if (version >= PakVersion.CompressionEncryption)
        {
            if (methodIndex != 0)
            {
                int blockCount = reader.ReadInt32();
                if (blockCount < 0)
                {
                    throw new ArchiveFormatException($"Negative block count {blockCount}.");
                }
                for (int i = 0; i < blockCount; ++i)
                {
                    long start = reader.ReadInt64();
                    long end = reader.ReadInt64();
                    if (version >= PakVersion.RelativeChunkOffsets)
                    {
                        start += offset;
                        end += offset;
                    }
                    blocks.Add(new PakCompressedBlock(start, end));
                }
            }
            flags = (PakEntryFlags)reader.ReadByte();
            blockSize = reader.ReadUInt32();
        }

        return new PakEntry
        {
            RelativePath = relativePath,
            Offset = offset,
            Size = size,
            UncompressedSize = uncompressedSize,
            CompressionMethodIndex = methodIndex,
            Hash = hash,
            Flags = flags,
            CompressionBlockSize = blockSize,
            Blocks = blocks,
            HeaderSize = PakFormat.GetEntryHeaderSize(version, methodIndex != 0, blocks.Count),
        };
    }

    /// <summary>
    /// v10+ のビット詰めエントリ。先頭 uint32 のビット割当:
    /// 31=Offset が 32bit / 30=UncompressedSize が 32bit / 29=Size が 32bit / 28-23=圧縮メソッド /
    /// 22=暗号化 / 21-6=ブロック数 / 5-0=ブロックサイズ(2KiB 単位。0x3F なら続く uint32 が実サイズ)。
    /// </summary>
    internal static PakEntry DecodeEntry(byte[] encoded, int position, PakVersion version, string relativePath)
    {
        var reader = new SpanReader(encoded) { Position = position };
        uint value = reader.ReadUInt32();
        int methodIndex = (int)((value >> 23) & 0x3F);
        uint blockSize = 0;
        if (methodIndex != 0)
        {
            uint packed = value & 0x3F;
            blockSize = packed == 0x3F ? reader.ReadUInt32() : packed << 11;
        }
        bool offset32 = (value & (1u << 31)) != 0;
        long offset = offset32 ? reader.ReadUInt32() : reader.ReadInt64();
        bool uncompressed32 = (value & (1u << 30)) != 0;
        long uncompressedSize = uncompressed32 ? reader.ReadUInt32() : reader.ReadInt64();
        long size = uncompressedSize;
        if (methodIndex != 0)
        {
            bool size32 = (value & (1u << 29)) != 0;
            size = size32 ? reader.ReadUInt32() : reader.ReadInt64();
        }
        bool encrypted = (value & (1u << 22)) != 0;
        int blockCount = (int)((value >> 6) & 0xFFFF);

        var blocks = new List<PakCompressedBlock>(blockCount);
        int headerSize = PakFormat.GetEntryHeaderSize(version, methodIndex != 0, blockCount);
        if (blockCount == 1 && !encrypted)
        {
            blocks.Add(new PakCompressedBlock(offset + headerSize, offset + headerSize + size));
        }
        else if (blockCount > 0)
        {
            long alignment = encrypted ? PakFormat.AesBlockSize : 1;
            long cursor = offset + headerSize;
            for (int i = 0; i < blockCount; ++i)
            {
                uint compressedBlockSize = reader.ReadUInt32();
                blocks.Add(new PakCompressedBlock(cursor, cursor + compressedBlockSize));
                cursor += (compressedBlockSize + alignment - 1) / alignment * alignment;
            }
        }
        if (methodIndex != 0 && blockCount == 1)
        {
            blockSize = (uint)Math.Min(uncompressedSize, uint.MaxValue);
        }

        return new PakEntry
        {
            RelativePath = relativePath,
            Offset = offset,
            Size = size,
            UncompressedSize = uncompressedSize,
            CompressionMethodIndex = methodIndex,
            Flags = encrypted ? PakEntryFlags.Encrypted : PakEntryFlags.None,
            CompressionBlockSize = blockSize,
            Blocks = blocks,
            IsEncoded = true,
            HeaderSize = headerSize,
        };
    }

    // ---- data ----

    /// <summary>エントリ本体を展開して返す。暗号化・未対応 codec は <see cref="ArchiveReadException"/>。</summary>
    public byte[] ReadEntryData(PakEntry entry)
    {
        if (entry.IsDeleted)
        {
            throw new ArchiveReadException("Deleted record: no data.");
        }
        if (entry.IsEncrypted)
        {
            throw new ArchiveReadException($"Entry is AES-encrypted (key guid {Info.EncryptionKeyGuid}). This viewer has no key support yet.");
        }
        if (entry.UncompressedSize > int.MaxValue)
        {
            throw new ArchiveReadException($"Entry is too large to load in memory ({entry.UncompressedSize} bytes).");
        }

        if (!entry.IsCompressed)
        {
            return ReadRange(entry.DataOffset, entry.Size);
        }

        string method = Info.GetCompressionMethodName(entry.CompressionMethodIndex);
        Func<byte[], Stream> open = method.ToLowerInvariant() switch
        {
            "zlib" => bytes => new ZLibStream(new MemoryStream(bytes), CompressionMode.Decompress),
            "gzip" => bytes => new GZipStream(new MemoryStream(bytes), CompressionMode.Decompress),
            _ => throw new ArchiveReadException($"Compression method '{method}' is not supported by this viewer (Zlib/Gzip only)."),
        };

        var output = new MemoryStream((int)entry.UncompressedSize);
        foreach (PakCompressedBlock block in entry.Blocks)
        {
            byte[] compressed = ReadRange(block.Start, block.Length);
            using Stream inflater = open(compressed);
            inflater.CopyTo(output);
        }
        if (output.Length > entry.UncompressedSize)
        {
            output.SetLength(entry.UncompressedSize);
        }
        return output.ToArray();
    }

    private byte[] ReadRange(long offset, long length)
    {
        if (offset < 0 || length < 0 || length > int.MaxValue || offset + length > _stream.Length)
        {
            throw new ArchiveFormatException($"Data range [{offset}, +{length}) is outside the file.");
        }
        byte[] buffer = new byte[length];
        lock (_ioLock)
        {
            _stream.Position = offset;
            _stream.ReadExactly(buffer);
        }
        return buffer;
    }
}
