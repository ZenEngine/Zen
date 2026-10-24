namespace ZenEditor.Mvvm;

/// <summary>
/// ファイル/フォルダ選択ダイアログの契約(フレームワーク中立)。VM やモジュールはこれだけを見て、
/// Avalonia の StorageProvider には触れない。実装は <c>ZenEditor.UI</c>(Avalonia)がホストへ供給し、
/// 独立ツール(PakExplorer 等)もエディタ本体も同じ実装を使う。テストでは無対話の実装に差し替える。
/// 戻り値はローカルパス(選ばれなかった/ローカルでない場合は null)。
/// </summary>
public interface IFileDialogService
{
    /// <summary>開くファイルを選ぶ。<see cref="FileDialogOptions.AllowMultiple"/> が false なら 0 or 1 件。</summary>
    Task<IReadOnlyList<string>> PickOpenFilesAsync(FileDialogOptions options);

    /// <summary>保存先を選ぶ。キャンセルは null。</summary>
    Task<string?> PickSaveFileAsync(FileDialogOptions options);

    /// <summary>フォルダを選ぶ。キャンセルは null。</summary>
    Task<string?> PickFolderAsync(FileDialogOptions options);
}

/// <summary>ダイアログの指定。<see cref="Filters"/> が空なら「すべてのファイル」。</summary>
public sealed class FileDialogOptions
{
    public string? Title { get; init; }
    public IReadOnlyList<FileTypeFilter> Filters { get; init; } = [];
    public bool AllowMultiple { get; init; }
    /// <summary>保存ダイアログの既定ファイル名。</summary>
    public string? SuggestedFileName { get; init; }
    /// <summary>初期フォルダ(存在しなければ無視)。</summary>
    public string? InitialDirectory { get; init; }
}

/// <summary>拡張子フィルタ 1 行。拡張子はドット付き/無しどちらでも("pak" / ".pak")。</summary>
public sealed class FileTypeFilter
{
    public FileTypeFilter(string name, params string[] extensions)
    {
        Name = name;
        Extensions = extensions;
    }

    public string Name { get; }
    public IReadOnlyList<string> Extensions { get; }

    /// <summary>"*.pak" 形式のパターン列。</summary>
    public IReadOnlyList<string> Patterns => Extensions
        .Select(e => e.TrimStart('*', '.'))
        .Select(e => e.Length == 0 ? "*" : "*." + e)
        .ToList();
}

/// <summary>よく使う呼び方の糖衣。</summary>
public static class FileDialogServiceExtensions
{
    public static async Task<string?> PickOpenFileAsync(this IFileDialogService dialogs, string title, params FileTypeFilter[] filters)
    {
        IReadOnlyList<string> files = await dialogs.PickOpenFilesAsync(new FileDialogOptions { Title = title, Filters = filters });
        return files.Count > 0 ? files[0] : null;
    }

    public static Task<string?> PickSaveFileAsync(this IFileDialogService dialogs, string title, string suggestedFileName, params FileTypeFilter[] filters)
        => dialogs.PickSaveFileAsync(new FileDialogOptions { Title = title, SuggestedFileName = suggestedFileName, Filters = filters });

    public static Task<string?> PickFolderAsync(this IFileDialogService dialogs, string title)
        => dialogs.PickFolderAsync(new FileDialogOptions { Title = title });
}
