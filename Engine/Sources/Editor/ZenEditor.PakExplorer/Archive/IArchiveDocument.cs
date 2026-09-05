namespace ZenEditor.PakExplorer.Archive;

/// <summary>
/// 開いたアーカイブ 1 個。形式(.pak / 将来の .pac)ごとに実装し、UI はこの契約だけを使う。
/// スレッド: <see cref="ReadEntry"/> は UI スレッド外から呼ばれてよい(実装は read-only で再入可)。
/// </summary>
public interface IArchiveDocument : IDisposable
{
    /// <summary>ファイル名(表示用)。</summary>
    string Name { get; }

    /// <summary>ディスク上のパス。</summary>
    string FilePath { get; }

    /// <summary>形式ラベル("UE Pak v11" 等)。</summary>
    string FormatLabel { get; }

    IReadOnlyList<ArchiveEntry> Entries { get; }

    /// <summary>アーカイブ全体の情報(ヘッダ/インデックス)。詳細ペインにそのまま並べる。</summary>
    IReadOnlyList<KeyValuePair<string, string>> Properties { get; }

    /// <summary>
    /// エントリの内容(復号・展開済み)を返す。読めない形式(暗号化・未対応 codec)は
    /// <see cref="ArchiveReadException"/> を投げる。
    /// </summary>
    byte[] ReadEntry(ArchiveEntry entry);
}

public sealed class ArchiveReadException(string message) : Exception(message);

/// <summary>形式が壊れている/未対応のときに投げる。</summary>
public sealed class ArchiveFormatException(string message) : Exception(message);
