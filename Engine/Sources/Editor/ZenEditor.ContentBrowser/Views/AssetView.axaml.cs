using System;
using System.Collections.Generic;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Input;
using Avalonia.Interactivity;
using Avalonia.Markup.Xaml;
using Avalonia.Media;
using Avalonia.Platform.Storage;
using Avalonia.Threading;
using Avalonia.VisualTree;
using ZenEditor.ContentBrowser.ViewModels;

namespace ZenEditor.ContentBrowser.Views
{
    public partial class AssetView : UserControl
    {
        // ドロップ可否の明示色(可=緑/不可=赤)。半透明背景 + 枠 + 文言で示す。
        private static readonly IBrush OkBack = new SolidColorBrush(Color.FromArgb(0x33, 0x3F, 0xB9, 0x50));
        private static readonly IBrush OkBorder = new SolidColorBrush(Color.FromArgb(0xCC, 0x3F, 0xB9, 0x50));
        private static readonly IBrush DenyBack = new SolidColorBrush(Color.FromArgb(0x33, 0xE5, 0x48, 0x4D));
        private static readonly IBrush DenyBorder = new SolidColorBrush(Color.FromArgb(0xCC, 0xE5, 0x48, 0x4D));

        private AssetViewModel? _hookedVm;

        public AssetView()
        {
            InitializeComponent();
            // VM の「アイテムへスクロール」要求をグリッド(TileView)へ橋渡しする。DataContext 差し替えにも追従。
            DataContextChanged += (_, _) => HookScrollRequest();
            AddHandler(DragDrop.DragOverEvent, OnDragOver);
            AddHandler(DragDrop.DragLeaveEvent, OnDragLeave);
            AddHandler(DragDrop.DropEvent, OnDrop);
            // タイルビューの空き領域クリックで選択解除。アイテム上のクリックは ListBoxItem が press を
            // Handled にするが、handledEventsToo で拾い、アイテム上かどうかは祖先で判定する。
            AddHandler(PointerPressedEvent, OnPointerPressedMaybeClearSelection,
                RoutingStrategies.Bubble, handledEventsToo: true);
        }

        private void HookScrollRequest()
        {
            if (_hookedVm != null)
            {
                _hookedVm.ScrollToItemRequested -= OnScrollToItem;
                _hookedVm = null;
            }
            if (DataContext is AssetViewModel vm)
            {
                vm.ScrollToItemRequested += OnScrollToItem;
                _hookedVm = vm;
            }
        }

        private void OnScrollToItem(AssetViewItem item)
        {
            // レイアウト後(グリッド更新直後)に実体化されるので、次サイクルでスクロールする。
            Dispatcher.UIThread.Post(() => this.FindControl<ZenEditor.Controls.TileView>("Tiles")?.ScrollIntoView(item));
        }

        // アイテム外(タイルビュー内の空き領域)を押したら選択解除する。
        private void OnPointerPressedMaybeClearSelection(object? sender, PointerPressedEventArgs e)
        {
            if (e.Source is not Visual src)
            {
                return;
            }
            // アイテム(ListBoxItem)上なら通常選択に任せる。
            if (src.FindAncestorOfType<ListBoxItem>(includeSelf: true) is not null)
            {
                return;
            }
            // タイルビュー内の空き領域だけを対象に(ステータスバー等は無視)。
            if (src.FindAncestorOfType<ZenEditor.Controls.TileView>(includeSelf: true) is null)
            {
                return;
            }
            (DataContext as AssetViewModel)?.ClearSelection();
        }

        // ===== エクスプローラからのドラッグ&ドロップ インポート =====

        private void OnDragOver(object? sender, DragEventArgs e)
        {
            IReadOnlyList<string> files = ExtractFiles(e.Data);
            if (files.Count == 0)
            {
                // 外部ファイルでなければ、アプリ内ペイロード(アウトライナーのエンティティ等)を試す。
                bool accepted = DataContext is AssetViewModel dropVm && dropVm.CanAcceptDrop(e.Data);
                e.DragEffects = accepted ? DragDropEffects.Copy : DragDropEffects.None;
                if (accepted)
                {
                    ShowOverlay(true, 1);
                    e.Handled = true;
                }
                else
                {
                    HideOverlay();
                }
                return;
            }

            bool ok = DataContext is AssetViewModel vm && vm.CanImportFiles(files);
            e.DragEffects = ok ? DragDropEffects.Copy : DragDropEffects.None;
            ShowOverlay(ok, files.Count);
            e.Handled = true;
        }

        private void OnDragLeave(object? sender, RoutedEventArgs e) => HideOverlay();

        private async void OnDrop(object? sender, DragEventArgs e)
        {
            HideOverlay();
            if (DataContext is not AssetViewModel vm)
            {
                return;
            }

            IReadOnlyList<string> files = ExtractFiles(e.Data);
            if (files.Count == 0)
            {
                // アプリ内ペイロード(アウトライナーのエンティティ → Prefab 化など)。
                if (!vm.CanAcceptDrop(e.Data))
                {
                    return;
                }
                e.Handled = true;
                try
                {
                    await vm.DropAsync(e.Data);
                }
                catch (Exception ex)
                {
                    System.Diagnostics.Debug.WriteLine($"[ContentBrowser] Drop failed: {ex.Message}");
                }
                return;
            }

            e.Handled = true;
            // バックグラウンドでインポート(Fbx2Asset 起動等で時間がかかっても UI を固めない)。
            try
            {
                await vm.ImportFilesAsync(files);
            }
            catch (Exception ex)
            {
                System.Diagnostics.Debug.WriteLine($"[ContentBrowser] Import failed: {ex.Message}");
            }
        }

        private static IReadOnlyList<string> ExtractFiles(IDataObject data)
        {
            IEnumerable<IStorageItem>? items = data.GetFiles();
            if (items == null)
            {
                return Array.Empty<string>();
            }
            var paths = new List<string>();
            foreach (IStorageItem item in items)
            {
                // フォルダは対象外(ファイルのみ)。
                if (item is IStorageFile && item.TryGetLocalPath() is { } path)
                {
                    paths.Add(path);
                }
            }
            return paths;
        }

        private void ShowOverlay(bool ok, int count)
        {
            if (this.FindControl<Border>("DropOverlay") is not { } overlay ||
                this.FindControl<TextBlock>("DropHint") is not { } hint)
            {
                return;
            }
            overlay.Background = ok ? OkBack : DenyBack;
            overlay.BorderBrush = ok ? OkBorder : DenyBorder;
            hint.Foreground = ok ? OkBorder : DenyBorder;
            hint.Text = ok
                ? $"Drop to import {count} file{(count == 1 ? "" : "s")}"
                : "Can't import these files here";
            overlay.IsVisible = true;
        }

        private void HideOverlay()
        {
            if (this.FindControl<Border>("DropOverlay") is { } overlay)
            {
                overlay.IsVisible = false;
            }
        }

        // async 境界(イベントハンドラ)。シーン読み込み等の非同期 open をここで await し、例外を観測する。
        private async void OnItemDoubleTapped(object? sender, TappedEventArgs e)
        {
            // ダブルクリックされたアイテム（フォルダ or アセット）を実行する。
            if (e.Source is StyledElement element &&
                element.DataContext is AssetViewItem item &&
                DataContext is AssetViewModel viewModel)
            {
                e.Handled = true;
                try
                {
                    await viewModel.ActivateItemAsync(item);
                }
                catch (Exception ex)
                {
                    System.Diagnostics.Debug.WriteLine($"[ContentBrowser] Activate failed: {ex.Message}");
                }
            }
        }

        // ===== インライン リネーム。開始は keymap（F2→ContentBrowser.Rename）/コンテキストメニュー。
        //        確定/取消/フォーカス処理は InlineEditTextBox 側。 =====

        // Enter / フォーカスアウト / 外側クリックで確定。
        private void OnRenameCommitted(object? sender, RoutedEventArgs e)
        {
            if (sender is Control c && c.DataContext is AssetViewItem item)
            {
                // フォーカスイベント中にコレクションを差し替えると不安定なので次サイクルで確定する。
                Dispatcher.UIThread.Post(() => (DataContext as AssetViewModel)?.OnRenameCommitted(item));
            }
        }

        // Esc で取消。
        private void OnRenameCancelled(object? sender, RoutedEventArgs e)
        {
            if (sender is Control c && c.DataContext is AssetViewItem item)
            {
                (DataContext as AssetViewModel)?.OnRenameCancelled(item);
            }
        }

        private void InitializeComponent()
        {
            AvaloniaXamlLoader.Load(this);
        }
    }
}
