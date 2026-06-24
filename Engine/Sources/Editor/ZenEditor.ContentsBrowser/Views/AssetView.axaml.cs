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
using ZenEditor.ContentsBrowser.ViewModels;

namespace ZenEditor.ContentsBrowser.Views
{
    public partial class AssetView : UserControl
    {
        // ドロップ可否の明示色(可=緑/不可=赤)。半透明背景 + 枠 + 文言で示す。
        private static readonly IBrush OkBack = new SolidColorBrush(Color.FromArgb(0x33, 0x3F, 0xB9, 0x50));
        private static readonly IBrush OkBorder = new SolidColorBrush(Color.FromArgb(0xCC, 0x3F, 0xB9, 0x50));
        private static readonly IBrush DenyBack = new SolidColorBrush(Color.FromArgb(0x33, 0xE5, 0x48, 0x4D));
        private static readonly IBrush DenyBorder = new SolidColorBrush(Color.FromArgb(0xCC, 0xE5, 0x48, 0x4D));

        public AssetView()
        {
            InitializeComponent();
            AddHandler(DragDrop.DragOverEvent, OnDragOver);
            AddHandler(DragDrop.DragLeaveEvent, OnDragLeave);
            AddHandler(DragDrop.DropEvent, OnDrop);
        }

        // ===== エクスプローラからのドラッグ&ドロップ インポート =====

        private void OnDragOver(object? sender, DragEventArgs e)
        {
            IReadOnlyList<string> files = ExtractFiles(e.Data);
            if (files.Count == 0)
            {
                // 外部ファイルのドラッグでなければ関与しない。
                e.DragEffects = DragDropEffects.None;
                HideOverlay();
                return;
            }

            bool ok = DataContext is AssetViewModel vm && vm.CanImportFiles(files);
            e.DragEffects = ok ? DragDropEffects.Copy : DragDropEffects.None;
            ShowOverlay(ok, files.Count);
            e.Handled = true;
        }

        private void OnDragLeave(object? sender, RoutedEventArgs e) => HideOverlay();

        private void OnDrop(object? sender, DragEventArgs e)
        {
            HideOverlay();
            IReadOnlyList<string> files = ExtractFiles(e.Data);
            if (files.Count > 0 && DataContext is AssetViewModel vm)
            {
                vm.ImportFiles(files);
                e.Handled = true;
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
