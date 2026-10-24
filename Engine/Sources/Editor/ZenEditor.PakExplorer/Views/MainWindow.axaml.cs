using Avalonia.Controls;
using Avalonia.Controls.Primitives;
using Avalonia.Input;
using Avalonia.Interactivity;
using Avalonia.Platform.Storage;
using Avalonia.VisualTree;
using ZenEditor.PakExplorer.ViewModels;

namespace ZenEditor.PakExplorer.Views;

/// <summary>
/// 主窓。ロジックは VM(<see cref="MainViewModel"/>)。ここは View にしか出来ないことだけ:
/// メニュー組み立て・OS ドロップの受け口・ダブルクリックの行解決。
/// </summary>
public partial class MainWindow : Window
{
    public MainWindow()
    {
        InitializeComponent();

        AddHandler(DragDrop.DragEnterEvent, OnDragEnter);
        AddHandler(DragDrop.DragOverEvent, OnDragOver);
        AddHandler(DragDrop.DragLeaveEvent, OnDragLeave);
        AddHandler(DragDrop.DropEvent, OnDrop);

        DataContextChanged += (_, _) => BuildMenu();
    }

    private MainViewModel? ViewModel => DataContext as MainViewModel;

    private void BuildMenu()
    {
        if (ViewModel is not { } vm)
        {
            return;
        }
        TitleBar.Menu.ItemsSource = new[]
        {
            new MenuItem
            {
                Header = "_File",
                ItemsSource = new object[]
                {
                    new MenuItem { Header = "_Open…", InputGesture = new KeyGesture(Key.O, KeyModifiers.Control), Command = vm.OpenFileCommand },
                    new MenuItem { Header = "_Close", InputGesture = new KeyGesture(Key.W, KeyModifiers.Control), Command = vm.CloseArchiveCommand },
                    new Separator(),
                    new MenuItem { Header = "Extract _Selection to Folder…", Command = vm.ExtractToFolderCommand },
                    new MenuItem { Header = "Extract _File As…", Command = vm.ExtractSelectedCommand },
                    new MenuItem { Header = "Extract Current Fol_der…", Command = vm.ExtractFolderCommand },
                    new Separator(),
                    new MenuItem { Header = "E_xit", Command = new CommunityToolkit.Mvvm.Input.RelayCommand(Close) },
                },
            },
        };
    }

    // ---- drag & drop ----

    private static string? FirstLocalFile(DragEventArgs e)
    {
        if (!e.Data.Contains(DataFormats.Files))
        {
            return null;
        }
        return e.Data.GetFiles()?
            .OfType<IStorageFile>()
            .Select(f => f.TryGetLocalPath())
            .FirstOrDefault(p => !string.IsNullOrEmpty(p));
    }

    private void OnDragEnter(object? sender, DragEventArgs e) => OnDragOver(sender, e);

    private void OnDragOver(object? sender, DragEventArgs e)
    {
        bool ok = FirstLocalFile(e) is not null;
        e.DragEffects = ok ? DragDropEffects.Copy : DragDropEffects.None;
        DropHighlight.IsVisible = ok;
        e.Handled = true;
    }

    private void OnDragLeave(object? sender, RoutedEventArgs e) => DropHighlight.IsVisible = false;

    private async void OnDrop(object? sender, DragEventArgs e)
    {
        DropHighlight.IsVisible = false;
        string? path = FirstLocalFile(e);
        e.Handled = true;
        if (path is not null && ViewModel is { } vm)
        {
            await vm.OpenPathAsync(path);
        }
    }

    // ---- rows ----

    /// <summary>右クリックで未選択の行を押したら、その行だけを選択してからメニューを出す(エクスプローラ同様)。</summary>
    protected override void OnPointerPressed(PointerPressedEventArgs e)
    {
        base.OnPointerPressed(e);
        if (!e.GetCurrentPoint(this).Properties.IsRightButtonPressed || ViewModel is not { } vm)
        {
            return;
        }
        if (e.Source is Control source && source.FindAncestorOfType<TreeDataGridRow>(includeSelf: true) is { } rowControl
            && rowControl.DataContext is EntryRowViewModel row)
        {
            int index = vm.Rows.IndexOf(row);
            if (index >= 0 && !vm.SelectedRows.Contains(row))
            {
                vm.RowsSource.RowSelection!.Select(index);
            }
        }
    }

    private async void OnCopyPathClick(object? sender, RoutedEventArgs e)
    {
        if (ViewModel is not { } vm || vm.SelectedRows.Count == 0)
        {
            return;
        }
        string text = string.Join(Environment.NewLine, vm.SelectedRows.Select(r => r.Entry?.Path ?? "/" + r.Folder!.Path));
        if (Clipboard is { } clipboard)
        {
            await clipboard.SetTextAsync(text);
        }
    }

    /// <summary>Enter でも掘る(ダブルクリックと同じ)。Backspace の「上へ」は Window の KeyBinding。</summary>
    private void OnRowsKeyDown(object? sender, KeyEventArgs e)
    {
        if (e.Key == Key.Enter && ViewModel is { } vm && vm.RowsSource.RowSelection?.SelectedItem is { } row)
        {
            vm.ActivateRowCommand.Execute(row);
            e.Handled = true;
        }
    }

    private void OnRowsDoubleTapped(object? sender, TappedEventArgs e)
    {
        if (ViewModel is { } vm && vm.RowsSource.RowSelection?.SelectedItem is { } row)
        {
            vm.ActivateRowCommand.Execute(row);
        }
    }
}
