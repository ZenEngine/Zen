using ZenEditor.PakExplorer.Archive;

namespace ZenEditor.PakExplorer.ViewModels;

/// <summary>右ペイン(ファイル一覧)の 1 行。フォルダ行とファイル行の両方を表す(エクスプローラ同様)。</summary>
public sealed class EntryRowViewModel
{
    private EntryRowViewModel(string name, string relativePath, ArchiveEntry? entry, ArchiveFolder? folder)
    {
        Name = name;
        RelativePath = relativePath;
        Entry = entry;
        Folder = folder;
    }

    public static EntryRowViewModel ForFolder(ArchiveFolder folder)
        => new(folder.Name, folder.Name, null, folder);

    /// <param name="relativePath">検索結果で見せる、現在フォルダからの相対パス。通常表示はファイル名と同じ。</param>
    public static EntryRowViewModel ForFile(ArchiveEntry entry, string relativePath)
        => new(entry.Name, relativePath, entry, null);

    public string Name { get; }
    public string RelativePath { get; }
    public ArchiveEntry? Entry { get; }
    public ArchiveFolder? Folder { get; }

    public bool IsFolder => Folder is not null;

    /// <summary>Segoe Fluent Icons: フォルダ / ページ。</summary>
    public string Glyph => IsFolder ? FolderGlyph : FileGlyph;

    // PUA 文字は生で書かず文字コードで(書き直しで消える)。E8B7=フォルダ, E7C3=ページ。
    private static readonly string FolderGlyph = ((char)0xE8B7).ToString();
    private static readonly string FileGlyph = ((char)0xE7C3).ToString();

    public long Size => Folder?.TotalSize ?? Entry!.Size;
    public long StoredSize => Folder?.TotalStoredSize ?? Entry!.StoredSize;
    public string SizeText => SizeFormat.Format(Size);
    public string StoredSizeText => SizeFormat.Format(StoredSize);
    public string CompressionText => Folder is not null
        ? (Folder.TotalFileCount == 0 ? "-" : $"{Folder.TotalFileCount:N0} files")
        : Entry!.CompressionMethod;
    public string EncryptedText => Entry is { IsEncrypted: true } ? "yes" : string.Empty;
    public string OffsetText => Entry is null ? string.Empty : $"0x{Entry.Offset:X}";
    public string StateText => Entry is { IsDeleted: true } ? "deleted" : string.Empty;

    /// <summary>ソート用の型キー: フォルダが先。</summary>
    public int KindOrder => IsFolder ? 0 : 1;
}

public static class SizeFormat
{
    public static string Format(long bytes)
    {
        if (bytes < 1024)
        {
            return $"{bytes} B";
        }
        double value = bytes;
        string[] units = ["KiB", "MiB", "GiB", "TiB"];
        int unit = -1;
        while (value >= 1024 && unit < units.Length - 1)
        {
            value /= 1024;
            ++unit;
        }
        return value >= 100 ? $"{value:N0} {units[unit]}" : $"{value:N1} {units[unit]}";
    }
}
