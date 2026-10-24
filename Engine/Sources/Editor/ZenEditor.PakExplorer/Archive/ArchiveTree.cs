namespace ZenEditor.PakExplorer.Archive;

/// <summary>
/// エントリのパス群からフォルダツリーを組む(純関数・UI 非依存)。ルートは仮想 "/"。
/// 子フォルダは名前順、ファイルも名前順(序数・大文字小文字無視)で安定に並べる。
/// </summary>
public sealed class ArchiveFolder
{
    public ArchiveFolder(string name, string path)
    {
        Name = name;
        Path = path;
    }

    /// <summary>フォルダ名(ルートは "/")。</summary>
    public string Name { get; }

    /// <summary>ルートからのパス。ルートは "" 、それ以外は "a/b"(末尾スラッシュ無し)。</summary>
    public string Path { get; }

    public List<ArchiveFolder> Folders { get; } = new();
    public List<ArchiveEntry> Files { get; } = new();

    /// <summary>配下(再帰)のファイル数。</summary>
    public int TotalFileCount { get; internal set; }

    /// <summary>配下(再帰)の展開後サイズ合計。</summary>
    public long TotalSize { get; internal set; }

    /// <summary>配下(再帰)の格納サイズ合計。</summary>
    public long TotalStoredSize { get; internal set; }

    public IEnumerable<ArchiveEntry> EnumerateFilesRecursive()
    {
        foreach (ArchiveEntry file in Files)
        {
            yield return file;
        }
        foreach (ArchiveFolder folder in Folders)
        {
            foreach (ArchiveEntry file in folder.EnumerateFilesRecursive())
            {
                yield return file;
            }
        }
    }
}

public static class ArchiveTree
{
    public static ArchiveFolder Build(IEnumerable<ArchiveEntry> entries)
    {
        var root = new ArchiveFolder("/", string.Empty);
        var lookup = new Dictionary<string, ArchiveFolder>(StringComparer.Ordinal) { [string.Empty] = root };

        foreach (ArchiveEntry entry in entries)
        {
            string path = entry.Path.TrimStart('/');
            int slash = path.LastIndexOf('/');
            string directory = slash < 0 ? string.Empty : path[..slash];
            GetOrAddFolder(lookup, root, directory).Files.Add(entry);
        }

        Finalize(root);
        return root;
    }

    private static ArchiveFolder GetOrAddFolder(Dictionary<string, ArchiveFolder> lookup, ArchiveFolder root, string directory)
    {
        if (lookup.TryGetValue(directory, out ArchiveFolder? existing))
        {
            return existing;
        }

        int slash = directory.LastIndexOf('/');
        string parentPath = slash < 0 ? string.Empty : directory[..slash];
        string name = slash < 0 ? directory : directory[(slash + 1)..];
        ArchiveFolder parent = GetOrAddFolder(lookup, root, parentPath);
        var folder = new ArchiveFolder(name, directory);
        parent.Folders.Add(folder);
        lookup[directory] = folder;
        return folder;
    }

    private static void Finalize(ArchiveFolder folder)
    {
        folder.Folders.Sort((a, b) => string.Compare(a.Name, b.Name, StringComparison.OrdinalIgnoreCase));
        folder.Files.Sort((a, b) => string.Compare(a.Name, b.Name, StringComparison.OrdinalIgnoreCase));

        int count = folder.Files.Count;
        long size = 0;
        long stored = 0;
        foreach (ArchiveEntry file in folder.Files)
        {
            size += file.Size;
            stored += file.StoredSize;
        }
        foreach (ArchiveFolder child in folder.Folders)
        {
            Finalize(child);
            count += child.TotalFileCount;
            size += child.TotalSize;
            stored += child.TotalStoredSize;
        }
        folder.TotalFileCount = count;
        folder.TotalSize = size;
        folder.TotalStoredSize = stored;
    }
}
