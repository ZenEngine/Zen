namespace ZenEditor.PakExplorer.Archive;

/// <summary>
/// アーカイブ内の 1 ファイル(形式非依存)。UI はこれと <see cref="IArchiveDocument"/> だけを見る。
/// <see cref="Path"/> はアーカイブ内の絶対パス('/' 区切り。UE の .pak なら MountPoint + 相対パス)。
/// </summary>
public sealed class ArchiveEntry
{
    public required string Path { get; init; }
    public required long Size { get; init; }
    public required long StoredSize { get; init; }
    public required long Offset { get; init; }
    public required string CompressionMethod { get; init; }
    public bool IsEncrypted { get; init; }
    public bool IsDeleted { get; init; }
    /// <summary>形式固有の追加情報(詳細ペインにそのまま並べる)。</summary>
    public IReadOnlyList<KeyValuePair<string, string>> Details { get; init; } = [];

    public string Name
    {
        get
        {
            int slash = Path.LastIndexOf('/');
            return slash < 0 ? Path : Path[(slash + 1)..];
        }
    }

    public bool IsCompressed => StoredSize != Size || !string.Equals(CompressionMethod, "None", StringComparison.OrdinalIgnoreCase);
}
