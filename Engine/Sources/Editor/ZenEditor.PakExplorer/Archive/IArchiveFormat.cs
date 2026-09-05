namespace ZenEditor.PakExplorer.Archive;

/// <summary>
/// アーカイブ形式 1 種のプラグイン点。形式ごと(UE .pak / Zen .pac / 他エンジン)に 1 実装。
/// 判定はファイル先頭/末尾のバイト列で行う(拡張子は候補の絞り込みにだけ使う。同じ ".pak" でも
/// 中身は各エンジンで別物なので、拡張子だけで決めない)。
/// </summary>
public interface IArchiveFormat
{
    /// <summary>表示名("Unreal Engine Pak" 等)。</summary>
    string DisplayName { get; }

    /// <summary>この形式が通常使う拡張子(ドット付き・小文字)。ファイルダイアログのフィルタ用。</summary>
    IReadOnlyList<string> Extensions { get; }

    /// <summary>
    /// 先頭/末尾のバイト列からこの形式かを判定する。読み取り専用・副作用なし。
    /// 確信が持てるときだけ true(magic 一致等)。曖昧なら false にして次の形式へ譲る。
    /// </summary>
    bool CanOpen(ArchiveProbe probe);

    /// <summary>開いて文書を返す。判定済みでも壊れている場合は <see cref="ArchiveFormatException"/>。</summary>
    IArchiveDocument Open(string path);
}

/// <summary>判定用の材料。先頭と末尾の数 KiB を一度だけ読んで全形式へ回す。</summary>
public sealed class ArchiveProbe
{
    public const int WindowSize = 4096;

    public ArchiveProbe(string path, long length, byte[] head, byte[] tail)
    {
        Path = path;
        Length = length;
        Head = head;
        Tail = tail;
    }

    public string Path { get; }
    public long Length { get; }
    /// <summary>先頭 min(WindowSize, Length) バイト。</summary>
    public byte[] Head { get; }
    /// <summary>末尾 min(WindowSize, Length) バイト。</summary>
    public byte[] Tail { get; }

    public string Extension => System.IO.Path.GetExtension(Path).ToLowerInvariant();

    public static ArchiveProbe Read(string path)
    {
        using var stream = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.Read);
        long length = stream.Length;
        int window = (int)Math.Min(WindowSize, length);
        byte[] head = new byte[window];
        stream.Position = 0;
        stream.ReadExactly(head);
        byte[] tail = new byte[window];
        stream.Position = length - window;
        stream.ReadExactly(tail);
        return new ArchiveProbe(path, length, head, tail);
    }
}

/// <summary>
/// 登録済み形式の台帳。<see cref="Open"/> は probe を 1 回読んで、登録順に <see cref="IArchiveFormat.CanOpen"/> を試す。
/// 拡張子が一致する形式を先に試し、残りは後回し(拡張子は優先順だけを決め、除外はしない)。
/// </summary>
public sealed class ArchiveFormatRegistry
{
    private readonly List<IArchiveFormat> _formats = new();

    public IReadOnlyList<IArchiveFormat> Formats => _formats;

    public ArchiveFormatRegistry Register(IArchiveFormat format)
    {
        _formats.Add(format);
        return this;
    }

    /// <summary>形式を判定して開く。どの形式にも一致しなければ <see cref="ArchiveFormatException"/>。</summary>
    public IArchiveDocument Open(string path)
    {
        IArchiveFormat format = Detect(path)
            ?? throw new ArchiveFormatException(
                $"Unrecognized archive: '{System.IO.Path.GetFileName(path)}'. Known formats: {string.Join(", ", _formats.Select(f => f.DisplayName))}.");
        return format.Open(path);
    }

    public IArchiveFormat? Detect(string path)
    {
        ArchiveProbe probe = ArchiveProbe.Read(path);
        IEnumerable<IArchiveFormat> ordered = _formats
            .OrderByDescending(f => f.Extensions.Contains(probe.Extension));
        foreach (IArchiveFormat format in ordered)
        {
            if (format.CanOpen(probe))
            {
                return format;
            }
        }
        return null;
    }

    /// <summary>全形式の拡張子(重複除去)。ファイルダイアログのフィルタ用。</summary>
    public IReadOnlyList<string> AllExtensions
        => _formats.SelectMany(f => f.Extensions).Distinct().ToList();
}
