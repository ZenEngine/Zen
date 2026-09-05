using System.Buffers.Binary;
using System.Text;

namespace ZenEditor.PakExplorer.UnrealPak;

/// <summary>
/// UE の .pak コンテナのオンディスク定数。フッタ(FPakInfo 相当)はファイル末尾に固定長で置かれ、
/// その中のインデックス位置からエントリ表を読む。バージョンで footer/index/entry のレイアウトが変わる。
/// </summary>
public static class PakFormat
{
    public const uint Magic = 0x5A6F12E1;
    public const int CompressionMethodNameLength = 32;
    public const int MaxCompressionMethods = 5;
    /// <summary>v8 の初期形(4 スロット)。footer サイズだけが違うため両方試す。</summary>
    public const int LegacyMaxCompressionMethods = 4;
    public const int Sha1Size = 20;
    public const int AesBlockSize = 16;

    /// <summary>footer の直列化サイズ。バージョンとメソッドスロット数で決まる。</summary>
    public static int GetFooterSize(PakVersion version, int compressionMethodSlots)
    {
        int size = 1 /*bEncryptedIndex*/ + 4 /*magic*/ + 4 /*version*/ + 8 /*indexOffset*/ + 8 /*indexSize*/ + Sha1Size;
        if (version >= PakVersion.EncryptionKeyGuid)
        {
            size += 16;
        }
        if (version >= PakVersion.FNameBasedCompressionMethod)
        {
            size += CompressionMethodNameLength * compressionMethodSlots;
        }
        if (version == PakVersion.FrozenIndex)
        {
            size += 1;
        }
        return size;
    }

    /// <summary>
    /// エントリ本体の直前に置かれるエントリヘッダ(FPakEntry の直列化)のサイズ。
    /// データ先頭 = Offset + この値。
    /// </summary>
    public static int GetEntryHeaderSize(PakVersion version, bool isCompressed, int blockCount)
    {
        int size = 8 /*offset*/ + 8 /*size*/ + 8 /*uncompressedSize*/ + 4 /*compression method*/ + Sha1Size;
        if (version < PakVersion.NoTimestamps)
        {
            size += 8;
        }
        if (version >= PakVersion.CompressionEncryption)
        {
            size += 1 /*flags*/ + 4 /*compressionBlockSize*/;
            if (isCompressed)
            {
                size += 4 + 16 * blockCount;
            }
        }
        return size;
    }

    /// <summary>FString(int32 長 + 文字列 + NUL。負の長さは UTF-16)。</summary>
    public static string ReadFString(ref SpanReader reader)
    {
        int length = reader.ReadInt32();
        if (length == 0)
        {
            return string.Empty;
        }
        if (length < 0)
        {
            int chars = -length;
            ReadOnlySpan<byte> bytes = reader.ReadBytes(chars * 2);
            return Encoding.Unicode.GetString(bytes[..((chars - 1) * 2)]);
        }
        else
        {
            ReadOnlySpan<byte> bytes = reader.ReadBytes(length);
            return Encoding.Latin1.GetString(bytes[..(length - 1)]);
        }
    }

    public static void WriteFString(BinaryWriter writer, string value)
    {
        bool ascii = true;
        foreach (char c in value)
        {
            if (c >= 0x80)
            {
                ascii = false;
                break;
            }
        }
        if (ascii)
        {
            writer.Write(value.Length + 1);
            writer.Write(Encoding.Latin1.GetBytes(value));
            writer.Write((byte)0);
        }
        else
        {
            writer.Write(-(value.Length + 1));
            writer.Write(Encoding.Unicode.GetBytes(value));
            writer.Write((ushort)0);
        }
    }

    /// <summary>
    /// v11 のパス→ハッシュ(PathHashIndex のキー)。小文字化した UTF-16 バイト列の FNV-1a 64bit。
    /// 本ビューアは名前引きにこの索引を使わないため、fixture 生成側でのみ使う(実機 pak との一致は未検証)。
    /// </summary>
    public static ulong HashPath(string relativePath, ulong seed)
    {
        const ulong offsetBasis = 0xcbf29ce484222325;
        const ulong prime = 0x00000100000001b3;
        byte[] bytes = Encoding.Unicode.GetBytes(relativePath.ToLowerInvariant());
        ulong hash = offsetBasis + seed;
        foreach (byte b in bytes)
        {
            hash ^= b;
            hash *= prime;
        }
        return hash;
    }
}

public enum PakVersion
{
    Initial = 1,
    NoTimestamps = 2,
    CompressionEncryption = 3,
    IndexEncryption = 4,
    RelativeChunkOffsets = 5,
    DeleteRecords = 6,
    EncryptionKeyGuid = 7,
    FNameBasedCompressionMethod = 8,
    FrozenIndex = 9,
    PathHashIndex = 10,
    Fnv64BugFix = 11,
    Latest = Fnv64BugFix,
}

[Flags]
public enum PakEntryFlags : byte
{
    None = 0,
    Encrypted = 1,
    Deleted = 2,
}

/// <summary>footer(FPakInfo 相当)。</summary>
public sealed class PakInfo
{
    /// <summary>FGuid(A,B,C,D の uint32 ×4)を UE と同じ 32 桁 hex で保持。全ゼロ=鍵なし。</summary>
    public string EncryptionKeyGuid { get; init; } = new string('0', 32);
    public bool IsIndexEncrypted { get; init; }
    public PakVersion Version { get; init; }
    public long IndexOffset { get; init; }
    public long IndexSize { get; init; }
    public byte[] IndexHash { get; init; } = new byte[PakFormat.Sha1Size];
    public bool IsIndexFrozen { get; init; }
    /// <summary>index 0 は常に "None"。</summary>
    public IReadOnlyList<string> CompressionMethods { get; init; } = ["None"];
    public int FooterSize { get; init; }
    public int CompressionMethodSlots { get; init; }

    public string GetCompressionMethodName(int index)
        => index >= 0 && index < CompressionMethods.Count ? CompressionMethods[index] : $"#{index}";
}

/// <summary>圧縮ブロック(ファイル内絶対オフセット、[Start, End))。</summary>
public readonly record struct PakCompressedBlock(long Start, long End)
{
    public long Length => End - Start;
}

/// <summary>インデックスの 1 行(FPakEntry 相当)。オフセットは全て絶対に正規化済み。</summary>
public sealed class PakEntry
{
    /// <summary>MountPoint からの相対パス。</summary>
    public required string RelativePath { get; init; }
    public required long Offset { get; init; }
    public required long Size { get; init; }
    public required long UncompressedSize { get; init; }
    public required int CompressionMethodIndex { get; init; }
    public byte[] Hash { get; init; } = new byte[PakFormat.Sha1Size];
    public PakEntryFlags Flags { get; init; }
    public uint CompressionBlockSize { get; init; }
    public IReadOnlyList<PakCompressedBlock> Blocks { get; init; } = [];
    /// <summary>v10+ のビット詰め形から復号したか(診断表示用)。</summary>
    public bool IsEncoded { get; init; }
    /// <summary>エントリヘッダのサイズ(データ先頭 = Offset + HeaderSize)。</summary>
    public required int HeaderSize { get; init; }

    public bool IsEncrypted => (Flags & PakEntryFlags.Encrypted) != 0;
    public bool IsDeleted => (Flags & PakEntryFlags.Deleted) != 0;
    public bool IsCompressed => CompressionMethodIndex != 0;
    public long DataOffset => Offset + HeaderSize;
}

/// <summary>読み込んだインデックス全体。</summary>
public sealed class PakIndex
{
    public required string MountPoint { get; init; }
    public required IReadOnlyList<PakEntry> Entries { get; init; }
    public bool HasPathHashIndex { get; init; }
    public bool HasFullDirectoryIndex { get; init; }
    public ulong PathHashSeed { get; init; }
    public int EncodedEntryCount { get; init; }
    public bool IndexHashMatches { get; init; }
}

/// <summary>リトルエンディアンの読み手。範囲外は EndOfStreamException。</summary>
public ref struct SpanReader(ReadOnlySpan<byte> data)
{
    private readonly ReadOnlySpan<byte> _data = data;
    public int Position { get; set; }
    public int Remaining => _data.Length - Position;

    public ReadOnlySpan<byte> ReadBytes(int count)
    {
        if (count < 0 || count > Remaining)
        {
            throw new EndOfStreamException($"pak: read of {count} bytes at {Position} exceeds buffer ({_data.Length}).");
        }
        ReadOnlySpan<byte> slice = _data.Slice(Position, count);
        Position += count;
        return slice;
    }

    public byte ReadByte() => ReadBytes(1)[0];
    public int ReadInt32() => BinaryPrimitives.ReadInt32LittleEndian(ReadBytes(4));
    public uint ReadUInt32() => BinaryPrimitives.ReadUInt32LittleEndian(ReadBytes(4));
    public long ReadInt64() => BinaryPrimitives.ReadInt64LittleEndian(ReadBytes(8));
    public ulong ReadUInt64() => BinaryPrimitives.ReadUInt64LittleEndian(ReadBytes(8));
    /// <summary>FGuid(uint32 A,B,C,D)を UE の ToString 形式(32 桁 hex)で。</summary>
    public string ReadFGuid()
    {
        uint a = ReadUInt32();
        uint b = ReadUInt32();
        uint c = ReadUInt32();
        uint d = ReadUInt32();
        return $"{a:X8}{b:X8}{c:X8}{d:X8}";
    }
    /// <summary>FArchive の bool は uint32。</summary>
    public bool ReadBool32() => ReadUInt32() != 0;
}
