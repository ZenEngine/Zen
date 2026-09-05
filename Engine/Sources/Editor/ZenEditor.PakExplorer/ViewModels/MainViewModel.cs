using System.Collections.ObjectModel;
using System.Text;
using Avalonia.Controls;
using Avalonia.Controls.Models.TreeDataGrid;
using Avalonia.Controls.Templates;
using CommunityToolkit.Mvvm.ComponentModel;
using CommunityToolkit.Mvvm.Input;
using ZenEditor.Mvvm;
using ZenEditor.PakExplorer.Archive;

namespace ZenEditor.PakExplorer.ViewModels;

/// <summary>
/// ビューアの主 VM。アーカイブを開く → フォルダツリー(左)と現在フォルダの行(右)を組む。
/// 形式には依存しない(<see cref="IArchiveDocument"/> だけを見る)。
/// </summary>
public sealed partial class MainViewModel : ObservableObject
{
    private const int PreviewBytes = 512;

    private readonly ArchiveFormatRegistry _formats;
    private readonly IFileDialogService _dialogs;
    private CancellationTokenSource? _previewCts;

    public MainViewModel(ArchiveFormatRegistry formats, IFileDialogService dialogs)
    {
        _formats = formats;
        _dialogs = dialogs;

        RowsSource = new FlatTreeDataGridSource<EntryRowViewModel>(Rows)
        {
            Columns =
            {
                new TemplateColumn<EntryRowViewModel>(
                    "Name",
                    new FuncDataTemplate<EntryRowViewModel>((_, _) => new Views.EntryNameCell()),
                    null,
                    new GridLength(3, GridUnitType.Star),
                    new TemplateColumnOptions<EntryRowViewModel>
                    {
                        MinWidth = new GridLength(160, GridUnitType.Pixel),
                        CompareAscending = (a, b) => CompareRows(a, b, (x, y) => string.Compare(x.RelativePath, y.RelativePath, StringComparison.OrdinalIgnoreCase)),
                        CompareDescending = (a, b) => CompareRows(b, a, (x, y) => string.Compare(x.RelativePath, y.RelativePath, StringComparison.OrdinalIgnoreCase)),
                    }),
                new TextColumn<EntryRowViewModel, string>(
                    "Size", x => x.SizeText, new GridLength(90, GridUnitType.Pixel),
                    new TextColumnOptions<EntryRowViewModel>
                    {
                        TextAlignment = Avalonia.Media.TextAlignment.Right,
                        CompareAscending = (a, b) => CompareRows(a, b, (x, y) => x.Size.CompareTo(y.Size)),
                        CompareDescending = (a, b) => CompareRows(b, a, (x, y) => x.Size.CompareTo(y.Size)),
                    }),
                new TextColumn<EntryRowViewModel, string>(
                    "Stored", x => x.StoredSizeText, new GridLength(90, GridUnitType.Pixel),
                    new TextColumnOptions<EntryRowViewModel>
                    {
                        TextAlignment = Avalonia.Media.TextAlignment.Right,
                        CompareAscending = (a, b) => CompareRows(a, b, (x, y) => x.StoredSize.CompareTo(y.StoredSize)),
                        CompareDescending = (a, b) => CompareRows(b, a, (x, y) => x.StoredSize.CompareTo(y.StoredSize)),
                    }),
                new TextColumn<EntryRowViewModel, string>("Compression", x => x.CompressionText, new GridLength(100, GridUnitType.Pixel)),
                new TextColumn<EntryRowViewModel, string>("Encrypted", x => x.EncryptedText, new GridLength(70, GridUnitType.Pixel)),
                new TextColumn<EntryRowViewModel, string>("Offset", x => x.OffsetText, new GridLength(110, GridUnitType.Pixel)),
                new TextColumn<EntryRowViewModel, string>("State", x => x.StateText, new GridLength(1, GridUnitType.Star)),
            },
        };
        RowsSource.RowSelection!.SingleSelect = false;
        RowsSource.RowSelection.SelectionChanged += (_, _) => SyncSelectedRows();
    }

    // ---- state ----

    [ObservableProperty]
    [NotifyPropertyChangedFor(nameof(HasDocument), nameof(Title), nameof(WindowTitle))]
    [NotifyCanExecuteChangedFor(nameof(CloseArchiveCommand), nameof(ExtractFolderCommand))]
    public partial IArchiveDocument? Document { get; private set; }

    [ObservableProperty]
    public partial FolderNodeViewModel? RootFolder { get; private set; }

    [ObservableProperty]
    [NotifyCanExecuteChangedFor(nameof(NavigateUpCommand), nameof(ExtractFolderCommand))]
    public partial FolderNodeViewModel? SelectedFolder { get; set; }

    [ObservableProperty]
    [NotifyPropertyChangedFor(nameof(HasSelectedEntry), nameof(SelectedEntryPath))]
    [NotifyCanExecuteChangedFor(nameof(ExtractSelectedCommand))]
    public partial EntryRowViewModel? SelectedRow { get; private set; }

    [ObservableProperty]
    public partial string SearchText { get; set; } = string.Empty;

    [ObservableProperty]
    public partial string StatusText { get; private set; } = "Drop an archive here, or use File > Open.";

    [ObservableProperty]
    public partial string? ErrorText { get; private set; }

    [ObservableProperty]
    public partial bool IsBusy { get; private set; }

    [ObservableProperty]
    public partial string PreviewText { get; private set; } = string.Empty;

    public ObservableCollection<EntryRowViewModel> Rows { get; } = new();
    public FlatTreeDataGridSource<EntryRowViewModel> RowsSource { get; }
    public ObservableCollection<FolderNodeViewModel> TreeRoots { get; } = new();
    public ObservableCollection<FolderNodeViewModel> Breadcrumbs { get; } = new();
    public ObservableCollection<KeyValuePair<string, string>> ArchiveProperties { get; } = new();
    public ObservableCollection<KeyValuePair<string, string>> EntryDetails { get; } = new();

    public bool HasDocument => Document is not null;
    public bool HasSelectedEntry => SelectedRow?.Entry is not null;
    public string SelectedEntryPath => SelectedRow?.Entry?.Path ?? string.Empty;
    public string Title => Document is null ? "Pak Explorer" : $"{Document.Name}  ({Document.FormatLabel})";
    public string WindowTitle => Document is null ? "Pak Explorer" : $"{Document.Name} - Pak Explorer";
    public IReadOnlyList<string> SupportedExtensions => _formats.AllExtensions;

    // ---- open / close ----

    [RelayCommand]
    private async Task OpenFileAsync()
    {
        string? path = await _dialogs.PickOpenFileAsync(
            "Open Archive",
            new FileTypeFilter("Archives", SupportedExtensions.ToArray()),
            new FileTypeFilter("All files", "*"));
        if (path is not null)
        {
            await OpenPathAsync(path);
        }
    }

    /// <summary>ドロップ/引数/ダイアログから来たパスを開く。失敗は ErrorText に出し、前の文書は閉じる。</summary>
    [RelayCommand]
    public async Task OpenPathAsync(string path)
    {
        IsBusy = true;
        ErrorText = null;
        StatusText = $"Opening {Path.GetFileName(path)}...";
        try
        {
            IArchiveDocument document = await Task.Run(() => _formats.Open(path));
            ArchiveFolder root = await Task.Run(() => ArchiveTree.Build(document.Entries));
            Load(document, root);
        }
        catch (Exception ex) when (ex is ArchiveFormatException or ArchiveReadException or IOException or UnauthorizedAccessException or EndOfStreamException)
        {
            CloseArchive();
            ErrorText = ex.Message;
            StatusText = $"Failed to open {Path.GetFileName(path)}.";
        }
        finally
        {
            IsBusy = false;
        }
    }

    private void Load(IArchiveDocument document, ArchiveFolder root)
    {
        CloseArchive();
        Document = document;
        RootFolder = new FolderNodeViewModel(root, null) { IsExpanded = true };
        TreeRoots.Add(RootFolder);
        foreach (KeyValuePair<string, string> property in document.Properties)
        {
            ArchiveProperties.Add(property);
        }
        // 直下が 1 フォルダだけの階層(UE の "../../../Project/Content/")は最初から開いておく。
        FolderNodeViewModel cursor = RootFolder;
        while (cursor.Children.Count == 1 && cursor.Folder.Files.Count == 0)
        {
            cursor.IsExpanded = true;
            cursor = cursor.Children[0];
        }
        SelectedFolder = cursor;
        StatusText = $"{document.FormatLabel}  |  {document.Entries.Count:N0} entries  |  {SizeFormat.Format(root.TotalSize)} ({SizeFormat.Format(root.TotalStoredSize)} stored)";
    }

    [RelayCommand(CanExecute = nameof(HasDocument))]
    private void CloseArchive()
    {
        _previewCts?.Cancel();
        SelectedFolder = null;
        Rows.Clear();
        TreeRoots.Clear();
        Breadcrumbs.Clear();
        ArchiveProperties.Clear();
        EntryDetails.Clear();
        PreviewText = string.Empty;
        RootFolder = null;
        Document?.Dispose();
        Document = null;
        StatusText = "Drop an archive here, or use File > Open.";
    }

    // ---- navigation ----

    partial void OnSelectedFolderChanged(FolderNodeViewModel? value)
    {
        Breadcrumbs.Clear();
        if (value is not null)
        {
            foreach (FolderNodeViewModel node in value.AncestorsAndSelf())
            {
                Breadcrumbs.Add(node);
                node.IsExpanded = true;
            }
        }
        RebuildRows();
    }

    partial void OnSearchTextChanged(string value) => RebuildRows();

    partial void OnSelectedRowChanged(EntryRowViewModel? value) => UpdateEntryDetails(value);

    /// <summary>ツリー選択(TreeView の SelectedItem)を VM 側の選択へ写す。</summary>
    [RelayCommand]
    private void NavigateTo(FolderNodeViewModel? folder)
    {
        if (folder is not null)
        {
            SelectedFolder = folder;
        }
    }

    [RelayCommand(CanExecute = nameof(CanNavigateUp))]
    private void NavigateUp()
    {
        if (SelectedFolder?.Parent is { } parent)
        {
            SelectedFolder = parent;
        }
    }

    private bool CanNavigateUp() => SelectedFolder?.Parent is not null;

    /// <summary>行のダブルクリック: フォルダ行なら中へ入る。</summary>
    [RelayCommand]
    private void ActivateRow(EntryRowViewModel? row)
    {
        if (row?.Folder is null || SelectedFolder is null)
        {
            return;
        }
        // 検索結果からの遷移も考慮し、ツリー全体から該当ノードを引く。
        FolderNodeViewModel? target = SelectedFolder.FindChild(row.Folder)
            ?? RootFolder?.Descendants().FirstOrDefault(n => ReferenceEquals(n.Folder, row.Folder));
        if (target is not null)
        {
            SelectedFolder = target;
        }
    }

    private void RebuildRows()
    {
        Rows.Clear();
        if (SelectedFolder is null)
        {
            return;
        }
        ArchiveFolder folder = SelectedFolder.Folder;
        string search = SearchText.Trim();
        if (search.Length == 0)
        {
            foreach (ArchiveFolder child in folder.Folders)
            {
                Rows.Add(EntryRowViewModel.ForFolder(child));
            }
            foreach (ArchiveEntry file in folder.Files)
            {
                Rows.Add(EntryRowViewModel.ForFile(file, file.Name));
            }
        }
        else
        {
            // 検索中は配下を再帰で見せ、現在フォルダからの相対パスで表示する。
            int prefix = folder.Path.Length == 0 ? 0 : folder.Path.Length + 1;
            foreach (ArchiveEntry file in folder.EnumerateFilesRecursive())
            {
                string relative = file.Path.TrimStart('/')[prefix..];
                if (relative.Contains(search, StringComparison.OrdinalIgnoreCase))
                {
                    Rows.Add(EntryRowViewModel.ForFile(file, relative));
                }
            }
        }
        SelectedRow = null;
        SelectedRows.Clear();
        OnPropertyChanged(nameof(HasSelectedRows));
        ExtractToFolderCommand.NotifyCanExecuteChanged();
    }

    private static int CompareRows(EntryRowViewModel? a, EntryRowViewModel? b, Comparison<EntryRowViewModel> inner)
    {
        if (a is null || b is null)
        {
            return (a is null ? 0 : 1) - (b is null ? 0 : 1);
        }
        // 種別(フォルダ→ファイル)は昇降どちらでも固定。
        int kind = a.KindOrder.CompareTo(b.KindOrder);
        return kind != 0 ? kind : inner(a, b);
    }

    // ---- details / preview ----

    private void UpdateEntryDetails(EntryRowViewModel? row)
    {
        _previewCts?.Cancel();
        EntryDetails.Clear();
        PreviewText = string.Empty;
        if (row is null || Document is null)
        {
            return;
        }
        if (row.Folder is { } folder)
        {
            EntryDetails.Add(new("Path", "/" + folder.Path));
            EntryDetails.Add(new("Files", folder.TotalFileCount.ToString("N0")));
            EntryDetails.Add(new("Size", $"{folder.TotalSize:N0} bytes"));
            EntryDetails.Add(new("Stored", $"{folder.TotalStoredSize:N0} bytes"));
            return;
        }
        ArchiveEntry entry = row.Entry!;
        EntryDetails.Add(new("Path", entry.Path));
        EntryDetails.Add(new("Size", $"{entry.Size:N0} bytes"));
        EntryDetails.Add(new("Stored", $"{entry.StoredSize:N0} bytes"));
        EntryDetails.Add(new("Compression", entry.CompressionMethod));
        EntryDetails.Add(new("Encrypted", entry.IsEncrypted ? "yes" : "no"));
        foreach (KeyValuePair<string, string> detail in entry.Details)
        {
            EntryDetails.Add(detail);
        }
        _ = LoadPreviewAsync(Document, entry);
    }

    private async Task LoadPreviewAsync(IArchiveDocument document, ArchiveEntry entry)
    {
        var cts = new CancellationTokenSource();
        _previewCts = cts;
        try
        {
            string text = await Task.Run(() =>
            {
                try
                {
                    byte[] data = document.ReadEntry(entry);
                    return HexDump(data, PreviewBytes);
                }
                catch (Exception ex) when (ex is ArchiveReadException or ArchiveFormatException or IOException or InvalidDataException)
                {
                    return $"(preview unavailable: {ex.Message})";
                }
            }, cts.Token);
            if (!cts.IsCancellationRequested)
            {
                PreviewText = text;
            }
        }
        catch (OperationCanceledException)
        {
        }
    }

    internal static string HexDump(byte[] data, int maxBytes)
    {
        int length = Math.Min(data.Length, maxBytes);
        var sb = new StringBuilder(length * 4 + 64);
        for (int line = 0; line < length; line += 16)
        {
            sb.Append(line.ToString("X8")).Append("  ");
            for (int i = 0; i < 16; ++i)
            {
                if (line + i < length)
                {
                    sb.Append(data[line + i].ToString("X2")).Append(' ');
                }
                else
                {
                    sb.Append("   ");
                }
                if (i == 7)
                {
                    sb.Append(' ');
                }
            }
            sb.Append(" |");
            for (int i = 0; i < 16 && line + i < length; ++i)
            {
                byte b = data[line + i];
                sb.Append(b is >= 0x20 and < 0x7F ? (char)b : '.');
            }
            sb.Append('|').Append('\n');
        }
        if (data.Length > length)
        {
            sb.Append($"... ({data.Length - length:N0} more bytes)");
        }
        else if (data.Length == 0)
        {
            sb.Append("(empty)");
        }
        return sb.ToString();
    }

    // ---- extract (unpack) ----

    /// <summary>一覧で選択中の行(複数可)。右クリックメニュー/ツールバーの unpack 対象。</summary>
    public ObservableCollection<EntryRowViewModel> SelectedRows { get; } = new();

    public bool HasSelectedRows => SelectedRows.Count > 0;

    private void SyncSelectedRows()
    {
        SelectedRows.Clear();
        foreach (EntryRowViewModel? row in RowsSource.RowSelection!.SelectedItems)
        {
            if (row is not null)
            {
                SelectedRows.Add(row);
            }
        }
        SelectedRow = RowsSource.RowSelection.SelectedItem;
        OnPropertyChanged(nameof(HasSelectedRows));
        ExtractToFolderCommand.NotifyCanExecuteChanged();
    }

    /// <summary>単一ファイルを名前を付けて保存。</summary>
    [RelayCommand(CanExecute = nameof(HasSelectedEntry))]
    private async Task ExtractSelectedAsync()
    {
        if (Document is null || SelectedRow?.Entry is not { } entry)
        {
            return;
        }
        string? target = await _dialogs.PickSaveFileAsync("Extract File", entry.Name);
        if (target is null)
        {
            return;
        }
        await RunExtractAsync([(entry, target)]);
    }

    /// <summary>
    /// 選択行(ファイル/フォルダ混在・複数可)を指定フォルダへ unpack。現在フォルダからの相対パスを保つ
    /// (Sub/Deep.uexp → &lt;dir&gt;/Sub/Deep.uexp)。検索中の行も相対パス付きなので同じ規則で落ちる。
    /// </summary>
    [RelayCommand(CanExecute = nameof(HasSelectedRows))]
    private async Task ExtractToFolderAsync()
    {
        if (Document is null || SelectedFolder is null || SelectedRows.Count == 0)
        {
            return;
        }
        string? directory = await _dialogs.PickFolderAsync("Extract Selection To");
        if (directory is null)
        {
            return;
        }
        ArchiveFolder current = SelectedFolder.Folder;
        var jobs = new List<(ArchiveEntry, string)>();
        foreach (EntryRowViewModel row in SelectedRows.ToList())
        {
            if (row.Entry is { } entry)
            {
                jobs.Add((entry, TargetPath(directory, RelativeTo(current, entry))));
            }
            else if (row.Folder is { } folder)
            {
                foreach (ArchiveEntry entry2 in folder.EnumerateFilesRecursive())
                {
                    jobs.Add((entry2, TargetPath(directory, RelativeTo(current, entry2))));
                }
            }
        }
        await RunExtractAsync(jobs);
    }

    /// <summary>ツリーのフォルダ(引数 null なら選択中)を丸ごと指定フォルダへ unpack。</summary>
    [RelayCommand(CanExecute = nameof(CanExtractFolder))]
    private async Task ExtractFolderAsync(FolderNodeViewModel? node)
    {
        node ??= SelectedFolder;
        if (Document is null || node is null)
        {
            return;
        }
        string? directory = await _dialogs.PickFolderAsync($"Extract '{node.Name}' To");
        if (directory is null)
        {
            return;
        }
        ArchiveFolder folder = node.Folder;
        var jobs = new List<(ArchiveEntry, string)>();
        foreach (ArchiveEntry entry in folder.EnumerateFilesRecursive())
        {
            jobs.Add((entry, TargetPath(directory, RelativeTo(folder, entry))));
        }
        await RunExtractAsync(jobs);
    }

    private bool CanExtractFolder(FolderNodeViewModel? node) => HasDocument && (node ?? SelectedFolder) is not null;

    /// <summary>フォルダからのアーカイブ内相対パス('/' 区切り)。</summary>
    internal static string RelativeTo(ArchiveFolder folder, ArchiveEntry entry)
    {
        string full = entry.Path.TrimStart('/');
        int prefix = folder.Path.Length == 0 ? 0 : folder.Path.Length + 1;
        return full.Length > prefix && full.StartsWith(folder.Path, StringComparison.Ordinal) ? full[prefix..] : entry.Name;
    }

    /// <summary>
    /// 出力先のローカルパス。".." 成分はディレクトリ脱出になるので "__" に置換し、区切りを OS 形へ。
    /// </summary>
    internal static string TargetPath(string directory, string relativePath)
    {
        string[] parts = relativePath.Split('/', StringSplitOptions.RemoveEmptyEntries)
            .Select(p => p == ".." || p == "." ? "__" : p)
            .ToArray();
        return Path.Combine([directory, .. parts]);
    }

    private async Task RunExtractAsync(IReadOnlyList<(ArchiveEntry Entry, string Target)> jobs)
    {
        IArchiveDocument document = Document!;
        IsBusy = true;
        ErrorText = null;
        int done = 0;
        var failures = new List<string>();
        try
        {
            await Task.Run(() =>
            {
                foreach ((ArchiveEntry entry, string target) in jobs)
                {
                    try
                    {
                        byte[] data = document.ReadEntry(entry);
                        Directory.CreateDirectory(Path.GetDirectoryName(target)!);
                        File.WriteAllBytes(target, data);
                        ++done;
                    }
                    catch (Exception ex) when (ex is ArchiveReadException or ArchiveFormatException or IOException or InvalidDataException or UnauthorizedAccessException)
                    {
                        failures.Add($"{entry.Name}: {ex.Message}");
                    }
                }
            });
        }
        finally
        {
            IsBusy = false;
        }
        LastExtractCount = done;
        StatusText = failures.Count == 0
            ? $"Extracted {done:N0} file(s)."
            : $"Extracted {done:N0} file(s), {failures.Count:N0} failed.";
        if (failures.Count > 0)
        {
            ErrorText = string.Join(Environment.NewLine, failures.Take(10));
        }
    }

    /// <summary>直近の unpack で書けたファイル数(テスト/表示用)。</summary>
    public int LastExtractCount { get; private set; }
}
