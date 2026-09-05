using System.IO.Compression;
using System.Security.Cryptography;
using System.Text;

namespace ZenEditor.PakExplorer.UnrealPak;

/// <summary>
/// テスト/モック用の .pak 書き手。UnrealPak が無い環境で読み手を検証するための最小実装で、
/// v8(旧 index)と v11(primary + PathHash + FullDirectory index)を出せる。暗号化は書かない。
/// 実機 pak との互換は読み手の契約(本書き手の出力を UE が読めるか)までは保証しない。
/// </summary>
public sealed class PakWriterOptions
{
    public PakVersion Version { get; init; } = PakVersion.Latest;
    public string MountPoint { get; init; } = "../../../";
    /// <summary>"None" か "Zlib"。</summary>
    public string Compression { get; init; } = "None";
    public int CompressionBlockSize { get; init; } = 64 * 1024;
    /// <summary>v10+ でエントリをビット詰め形にするか(false なら完全形リストへ)。</summary>
    public bool EncodeEntries { get; init; } = true;
    public ulong PathHashSeed { get; init; } = 0x1234_5678_9ABC_DEF0;
}

public static class PakWriter
{
    public static void Write(string path, IReadOnlyList<(string RelativePath, byte[] Data)> files, PakWriterOptions? options = null)
    {
        options ??= new PakWriterOptions();
        using var stream = new FileStream(path, FileMode.Create, FileAccess.Write, FileShare.None);
        Write(stream, files, options);
    }

    public static void Write(Stream stream, IReadOnlyList<(string RelativePath, byte[] Data)> files, PakWriterOptions options)
    {
        if (options.Version < PakVersion.CompressionEncryption)
        {
            throw new NotSupportedException("PakWriter supports pak v3 and later.");
        }
        bool wantCompress = string.Equals(options.Compression, "Zlib", StringComparison.OrdinalIgnoreCase);
        var writer = new BinaryWriter(stream, Encoding.Latin1, leaveOpen: true);

        // ---- entries ----
        var entries = new List<PakEntry>(files.Count);
        foreach ((string relativePath, byte[] data) in files)
        {
            long offset = stream.Position;
            // 空ファイルは圧縮しない(UE の書き手と同じ: ブロック 0 個の圧縮エントリは作らない)。
            bool compress = wantCompress && data.Length > 0;
            int methodIndex = compress ? 1 : 0;
            List<byte[]> blocks = compress ? CompressBlocks(data, options.CompressionBlockSize) : [];
            long size = compress ? blocks.Sum(b => (long)b.Length) : data.Length;
            int headerSize = PakFormat.GetEntryHeaderSize(options.Version, compress, blocks.Count);

            var relBlocks = new List<PakCompressedBlock>();
            long cursor = headerSize;
            foreach (byte[] block in blocks)
            {
                relBlocks.Add(new PakCompressedBlock(cursor, cursor + block.Length));
                cursor += block.Length;
            }

            byte[] hash = SHA1.HashData(data);
            var entry = new PakEntry
            {
                RelativePath = relativePath,
                Offset = offset,
                Size = size,
                UncompressedSize = data.Length,
                CompressionMethodIndex = methodIndex,
                Hash = hash,
                Flags = PakEntryFlags.None,
                CompressionBlockSize = compress ? (uint)options.CompressionBlockSize : 0,
                Blocks = relBlocks.Select(b => new PakCompressedBlock(b.Start + offset, b.End + offset)).ToList(),
                HeaderSize = headerSize,
            };
            entries.Add(entry);

            // データ側ヘッダ(Offset フィールドは 0 で書く: UE の書き手と同じ)。
            WriteFullEntry(writer, entry, options.Version, offsetField: 0, relativeBlocks: relBlocks);
            if (compress)
            {
                foreach (byte[] block in blocks)
                {
                    writer.Write(block);
                }
            }
            else
            {
                writer.Write(data);
            }
        }

        // ---- index ----
        long indexOffset = stream.Position;
        byte[] primary;
        byte[]? pathHash = null;
        byte[]? fullDirectory = null;
        if (options.Version >= PakVersion.PathHashIndex)
        {
            (primary, pathHash, fullDirectory) = BuildModernIndex(entries, options, indexOffset);
        }
        else
        {
            primary = BuildLegacyIndex(entries, options);
        }
        writer.Write(primary);
        if (pathHash is not null)
        {
            writer.Write(pathHash);
        }
        if (fullDirectory is not null)
        {
            writer.Write(fullDirectory);
        }

        // ---- footer ----
        if (options.Version >= PakVersion.EncryptionKeyGuid)
        {
            writer.Write(new byte[16]);
        }
        writer.Write((byte)0);
        writer.Write(PakFormat.Magic);
        writer.Write((int)options.Version);
        writer.Write(indexOffset);
        writer.Write((long)primary.Length);
        writer.Write(SHA1.HashData(primary));
        if (options.Version == PakVersion.FrozenIndex)
        {
            writer.Write((byte)0);
        }
        if (options.Version >= PakFormat_FNameVersion)
        {
            for (int i = 0; i < PakFormat.MaxCompressionMethods; ++i)
            {
                byte[] slot = new byte[PakFormat.CompressionMethodNameLength];
                if (i == 0 && wantCompress)
                {
                    Encoding.ASCII.GetBytes("Zlib").CopyTo(slot, 0);
                }
                writer.Write(slot);
            }
        }
        writer.Flush();
    }

    private const PakVersion PakFormat_FNameVersion = PakVersion.FNameBasedCompressionMethod;

    private static List<byte[]> CompressBlocks(byte[] data, int blockSize)
    {
        var blocks = new List<byte[]>();
        if (data.Length == 0)
        {
            return blocks;
        }
        for (int start = 0; start < data.Length; start += blockSize)
        {
            int length = Math.Min(blockSize, data.Length - start);
            using var buffer = new MemoryStream();
            using (var zlib = new ZLibStream(buffer, CompressionLevel.Optimal, leaveOpen: true))
            {
                zlib.Write(data, start, length);
            }
            blocks.Add(buffer.ToArray());
        }
        return blocks;
    }

    private static void WriteFullEntry(BinaryWriter writer, PakEntry entry, PakVersion version, long offsetField, IReadOnlyList<PakCompressedBlock> relativeBlocks)
    {
        writer.Write(offsetField);
        writer.Write(entry.Size);
        writer.Write(entry.UncompressedSize);
        if (version < PakVersion.FNameBasedCompressionMethod)
        {
            writer.Write(entry.CompressionMethodIndex == 0 ? 0 : 1);
        }
        else
        {
            writer.Write(entry.CompressionMethodIndex);
        }
        writer.Write(entry.Hash);
        if (entry.IsCompressed)
        {
            writer.Write(relativeBlocks.Count);
            foreach (PakCompressedBlock block in relativeBlocks)
            {
                writer.Write(block.Start);
                writer.Write(block.End);
            }
        }
        writer.Write((byte)entry.Flags);
        writer.Write(entry.CompressionBlockSize);
    }

    private static byte[] BuildLegacyIndex(List<PakEntry> entries, PakWriterOptions options)
    {
        using var buffer = new MemoryStream();
        var w = new BinaryWriter(buffer, Encoding.Latin1, leaveOpen: true);
        PakFormat.WriteFString(w, options.MountPoint);
        w.Write(entries.Count);
        foreach (PakEntry entry in entries)
        {
            PakFormat.WriteFString(w, entry.RelativePath);
            WriteFullEntry(w, entry, options.Version, entry.Offset, RelativeBlocksOf(entry));
        }
        w.Flush();
        return buffer.ToArray();
    }

    private static List<PakCompressedBlock> RelativeBlocksOf(PakEntry entry)
        => entry.Blocks.Select(b => new PakCompressedBlock(b.Start - entry.Offset, b.End - entry.Offset)).ToList();

    private static (byte[] Primary, byte[] PathHash, byte[] FullDirectory) BuildModernIndex(List<PakEntry> entries, PakWriterOptions options, long indexOffset)
    {
        // エントリ位置(FPakEntryLocation): 詰め形は encoded バッファ内オフセット、完全形は -(listIndex+1)。
        using var encoded = new MemoryStream();
        var encodedWriter = new BinaryWriter(encoded, Encoding.Latin1, leaveOpen: true);
        var locations = new int[entries.Count];
        var fullEntries = new List<PakEntry>();
        for (int i = 0; i < entries.Count; ++i)
        {
            if (options.EncodeEntries)
            {
                locations[i] = (int)encoded.Position;
                EncodeEntry(encodedWriter, entries[i]);
            }
            else
            {
                locations[i] = -(fullEntries.Count + 1);
                fullEntries.Add(entries[i]);
            }
        }
        encodedWriter.Flush();

        // ディレクトリ索引: "/"(ルート) と "Sub/Dir/" → {ファイル名 → location}。
        var directories = new SortedDictionary<string, List<(string File, int Location)>>(StringComparer.Ordinal);
        for (int i = 0; i < entries.Count; ++i)
        {
            string rel = entries[i].RelativePath;
            int slash = rel.LastIndexOf('/');
            string directory = slash < 0 ? "/" : rel[..(slash + 1)];
            string file = slash < 0 ? rel : rel[(slash + 1)..];
            if (!directories.TryGetValue(directory, out var list))
            {
                directories[directory] = list = new List<(string, int)>();
            }
            list.Add((file, locations[i]));
        }
        byte[] directoryIndex;
        using (var buffer = new MemoryStream())
        {
            var w = new BinaryWriter(buffer, Encoding.Latin1, leaveOpen: true);
            w.Write(directories.Count);
            foreach ((string directory, var list) in directories)
            {
                PakFormat.WriteFString(w, directory);
                w.Write(list.Count);
                foreach ((string file, int location) in list)
                {
                    PakFormat.WriteFString(w, file);
                    w.Write(location);
                }
            }
            w.Flush();
            directoryIndex = buffer.ToArray();
        }

        // PathHashIndex: {hash → location} の後に pruned directory index(ここでは全体と同じ)。
        byte[] pathHash;
        using (var buffer = new MemoryStream())
        {
            var w = new BinaryWriter(buffer, Encoding.Latin1, leaveOpen: true);
            w.Write(entries.Count);
            for (int i = 0; i < entries.Count; ++i)
            {
                w.Write(PakFormat.HashPath(entries[i].RelativePath, options.PathHashSeed));
                w.Write(locations[i]);
            }
            w.Write(directoryIndex);
            w.Flush();
            pathHash = buffer.ToArray();
        }

        // primary はサイズが二次索引の位置に影響するので 2 パス: まず本体を組んで長さを得る。
        byte[] primary = BuildPrimary(0, 0);
        long pathHashOffset = indexOffset + primary.Length;
        long fullDirectoryOffset = pathHashOffset + pathHash.Length;
        primary = BuildPrimary(pathHashOffset, fullDirectoryOffset);
        return (primary, pathHash, directoryIndex);

        byte[] BuildPrimary(long pathHashOffset, long fullDirectoryOffset)
        {
            using var buffer = new MemoryStream();
            var w = new BinaryWriter(buffer, Encoding.Latin1, leaveOpen: true);
            PakFormat.WriteFString(w, options.MountPoint);
            w.Write(entries.Count);
            w.Write(options.PathHashSeed);
            w.Write(1);
            w.Write(pathHashOffset);
            w.Write((long)pathHash.Length);
            w.Write(SHA1.HashData(pathHash));
            w.Write(1);
            w.Write(fullDirectoryOffset);
            w.Write((long)directoryIndex.Length);
            w.Write(SHA1.HashData(directoryIndex));
            w.Write((int)encoded.Length);
            w.Write(encoded.ToArray());
            w.Write(fullEntries.Count);
            foreach (PakEntry entry in fullEntries)
            {
                WriteFullEntry(w, entry, options.Version, entry.Offset, RelativeBlocksOf(entry));
            }
            w.Flush();
            return buffer.ToArray();
        }
    }

    /// <summary><see cref="PakReader.DecodeEntry"/> の逆。</summary>
    private static void EncodeEntry(BinaryWriter w, PakEntry entry)
    {
        bool offset32 = entry.Offset <= uint.MaxValue;
        bool uncompressed32 = entry.UncompressedSize <= uint.MaxValue;
        bool size32 = entry.Size <= uint.MaxValue;
        int blockCount = entry.IsCompressed ? entry.Blocks.Count : 0;
        uint packedBlockSize = 0;
        bool explicitBlockSize = false;
        if (entry.IsCompressed)
        {
            uint units = entry.CompressionBlockSize >> 11;
            if (units >= 0x3F || (units << 11) != entry.CompressionBlockSize)
            {
                packedBlockSize = 0x3F;
                explicitBlockSize = true;
            }
            else
            {
                packedBlockSize = units;
            }
        }
        uint value = 0;
        if (offset32) value |= 1u << 31;
        if (uncompressed32) value |= 1u << 30;
        if (size32) value |= 1u << 29;
        value |= (uint)entry.CompressionMethodIndex << 23;
        if (entry.IsEncrypted) value |= 1u << 22;
        value |= (uint)blockCount << 6;
        value |= packedBlockSize;
        w.Write(value);
        if (explicitBlockSize)
        {
            w.Write(entry.CompressionBlockSize);
        }
        if (offset32) w.Write((uint)entry.Offset); else w.Write(entry.Offset);
        if (uncompressed32) w.Write((uint)entry.UncompressedSize); else w.Write(entry.UncompressedSize);
        if (entry.IsCompressed)
        {
            if (size32) w.Write((uint)entry.Size); else w.Write(entry.Size);
        }
        if (blockCount > 1 || (blockCount == 1 && entry.IsEncrypted))
        {
            foreach (PakCompressedBlock block in entry.Blocks)
            {
                w.Write((uint)block.Length);
            }
        }
    }
}
