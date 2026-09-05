using System.Buffers.Binary;
using ZenEditor.PakExplorer.Archive;

namespace ZenEditor.PakExplorer.UnrealPak;

/// <summary>UE .pak の <see cref="IArchiveFormat"/> 実装。判定は末尾の footer magic。</summary>
public sealed class UePakFormat : IArchiveFormat
{
    public string DisplayName => "Unreal Engine Pak";

    public IReadOnlyList<string> Extensions { get; } = [".pak"];

    public bool CanOpen(ArchiveProbe probe)
    {
        // footer 内の magic 位置はバージョンで変わるので、末尾窓の中を全 footer サイズ候補で探す。
        ReadOnlySpan<byte> tail = probe.Tail;
        for (int v = (int)PakVersion.Latest; v >= (int)PakVersion.Initial; --v)
        {
            foreach (int slots in v == (int)PakVersion.FNameBasedCompressionMethod
                         ? new[] { PakFormat.MaxCompressionMethods, PakFormat.LegacyMaxCompressionMethods }
                         : new[] { PakFormat.MaxCompressionMethods })
            {
                int footer = PakFormat.GetFooterSize((PakVersion)v, slots);
                if (footer > tail.Length)
                {
                    continue;
                }
                int magicAt = tail.Length - footer + (v >= (int)PakVersion.EncryptionKeyGuid ? 16 : 0) + 1;
                if (BinaryPrimitives.ReadUInt32LittleEndian(tail[magicAt..]) == PakFormat.Magic
                    && BinaryPrimitives.ReadInt32LittleEndian(tail[(magicAt + 4)..]) == v)
                {
                    return true;
                }
            }
        }
        return false;
    }

    public IArchiveDocument Open(string path) => new UePakDocument(PakReader.Open(path));
}

/// <summary><see cref="PakReader"/> を <see cref="IArchiveDocument"/> に写す。</summary>
public sealed class UePakDocument : IArchiveDocument
{
    private readonly PakReader _reader;
    private readonly Dictionary<ArchiveEntry, PakEntry> _map = new(ReferenceEqualityComparer.Instance);

    public UePakDocument(PakReader reader)
    {
        _reader = reader;
        PakInfo info = reader.Info;
        PakIndex index = reader.Index;

        var entries = new List<ArchiveEntry>(index.Entries.Count);
        foreach (PakEntry pakEntry in index.Entries)
        {
            var entry = new ArchiveEntry
            {
                Path = index.MountPoint + pakEntry.RelativePath,
                Size = pakEntry.UncompressedSize,
                StoredSize = pakEntry.Size,
                Offset = pakEntry.Offset,
                CompressionMethod = info.GetCompressionMethodName(pakEntry.CompressionMethodIndex),
                IsEncrypted = pakEntry.IsEncrypted,
                IsDeleted = pakEntry.IsDeleted,
                Details = BuildDetails(pakEntry),
            };
            entries.Add(entry);
            _map[entry] = pakEntry;
        }
        Entries = entries;

        Properties =
        [
            new("Format", FormatLabel),
            new("File size", $"{reader.FileLength:N0} bytes"),
            new("Mount point", index.MountPoint),
            new("Entries", index.Entries.Count.ToString("N0")),
            new("Index offset", $"0x{info.IndexOffset:X}"),
            new("Index size", $"{info.IndexSize:N0} bytes"),
            new("Index SHA-1", index.IndexHashMatches ? "OK" : "MISMATCH"),
            new("Index encrypted", info.IsIndexEncrypted ? "yes" : "no"),
            new("Encryption key GUID", info.EncryptionKeyGuid),
            new("Compression methods", string.Join(", ", info.CompressionMethods)),
            new("Footer size", $"{info.FooterSize} bytes ({info.CompressionMethodSlots} method slots)"),
            new("Path hash index", index.HasPathHashIndex ? $"yes (seed 0x{index.PathHashSeed:X16})" : "no"),
            new("Full directory index", index.HasFullDirectoryIndex ? "yes" : "no"),
            new("Bit-packed entries", index.EncodedEntryCount.ToString("N0")),
        ];
    }

    public string Name => Path.GetFileName(_reader.FilePath);
    public string FilePath => _reader.FilePath;
    public string FormatLabel => $"UE Pak v{(int)_reader.Info.Version}";
    public IReadOnlyList<ArchiveEntry> Entries { get; }
    public IReadOnlyList<KeyValuePair<string, string>> Properties { get; }

    public byte[] ReadEntry(ArchiveEntry entry)
    {
        if (!_map.TryGetValue(entry, out PakEntry? pakEntry))
        {
            throw new ArchiveReadException("Entry does not belong to this pak.");
        }
        return _reader.ReadEntryData(pakEntry);
    }

    public void Dispose() => _reader.Dispose();

    private static List<KeyValuePair<string, string>> BuildDetails(PakEntry e)
    {
        var details = new List<KeyValuePair<string, string>>
        {
            new("Entry offset", $"0x{e.Offset:X}"),
            new("Data offset", $"0x{e.DataOffset:X}"),
            new("Header size", $"{e.HeaderSize} bytes"),
            new("Flags", e.Flags == PakEntryFlags.None ? "-" : e.Flags.ToString()),
            new("Index form", e.IsEncoded ? "bit-packed" : "full"),
        };
        if (e.IsCompressed)
        {
            details.Add(new("Block size", $"{e.CompressionBlockSize:N0}"));
            details.Add(new("Blocks", e.Blocks.Count.ToString("N0")));
        }
        if (!e.IsEncoded)
        {
            details.Add(new("SHA-1", Convert.ToHexString(e.Hash)));
        }
        return details;
    }
}
