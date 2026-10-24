using System;
using System.Collections.Generic;
using System.Linq;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Controls.Templates;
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
            // 表示形式(タイル / リスト)。タイルのパネル・テンプレートは XAML の既定をそのまま覚えておく。
            // (このビューは XAML を自前で読むので名前付きフィールドは埋まらない = FindControl で引く。)
            ZenEditor.Controls.TileView tiles = TilesView;
            _tilePanel = tiles.ItemsPanel;
            _tileTemplate = tiles.ItemTemplate;
            AddHandler(DragDrop.DragOverEvent, OnDragOver);
            AddHandler(DragDrop.DragLeaveEvent, OnDragLeave);
            AddHandler(DragDrop.DropEvent, OnDrop);
            // タイルビューの空き領域クリックで選択解除。アイテム上のクリックは ListBoxItem が press を
            // Handled にするが、handledEventsToo で拾い、アイテム上かどうかは祖先で判定する。
            AddHandler(PointerPressedEvent, OnPointerPressedMaybeClearSelection,
                RoutingStrategies.Bubble, handledEventsToo: true);
            // アセットタイルのドラッグ源(アウトライナー/ビューポートへの配置等)。press で候補を記録し、
            // しきい値を超えて動いたら DoDragDrop を開始する(クリック選択/ダブルクリックを壊さない)。
            AddHandler(PointerPressedEvent, OnTilePointerPressedMaybeDrag,
                RoutingStrategies.Bubble, handledEventsToo: true);
            AddHandler(PointerMovedEvent, OnTilePointerMovedMaybeDrag,
                RoutingStrategies.Bubble, handledEventsToo: true);
            AddHandler(PointerReleasedEvent, (_, _) => _dragCandidate = null,
                RoutingStrategies.Bubble, handledEventsToo: true);
        }

        // ===== アセットタイルのドラッグ源 =====

        private (AssetViewItem Item, Point Origin)? _dragCandidate;
        private const double DragThreshold = 6; // px。クリック選択との切り分け

        private void OnTilePointerPressedMaybeDrag(object? sender, PointerPressedEventArgs e)
        {
            _dragCandidate = null;
            if (!e.GetCurrentPoint(this).Properties.IsLeftButtonPressed || e.Source is not Visual src)
            {
                return;
            }
            if (src.FindAncestorOfType<ListBoxItem>(includeSelf: true) is not { DataContext: AssetViewItem item }
                || item.IsFolder || !item.AssetId.IsValid)
            {
                return; // フォルダ/未確定アイテムはドラッグしない
            }
            _dragCandidate = (item, e.GetPosition(this));
        }

        private async void OnTilePointerMovedMaybeDrag(object? sender, PointerEventArgs e)
        {
            if (_dragCandidate is not { } candidate
                || !e.GetCurrentPoint(this).Properties.IsLeftButtonPressed)
            {
                return;
            }
            Point delta = e.GetPosition(this) - candidate.Origin;
            if (Math.Abs(delta.X) < DragThreshold && Math.Abs(delta.Y) < DragThreshold)
            {
                return;
            }
            _dragCandidate = null;

            // 掴んだタイルが選択に含まれるなら選択全体を、含まれないならそのタイルだけを運ぶ。
            IReadOnlyList<AssetViewItem> items =
                DataContext is AssetViewModel vm && vm.SelectedItems.Contains(candidate.Item)
                    ? vm.SelectedItems.Where(i => !i.IsFolder && i.AssetId.IsValid).ToList()
                    : new[] { candidate.Item };
            if (items.Count == 0)
            {
                return;
            }
            string payload =
                ZenEditor.Core.Services.AssetDragPayload.Encode(items.Select(i => (i.AssetId, i.TypeId)));
            var data = new DataObject();
            data.Set(ZenEditor.Core.Services.AssetDragPayload.Format, payload);
            // ビューポート(ネイティブ埋め込み窓)がドロップオーバーレイを出せるよう、開始/終了を通知する。
            ZenEditor.Core.Services.AssetDragPayload.NotifyDragStarted(payload);
            try
            {
                DragDropEffects result = await DragDrop.DoDragDrop(e, data, DragDropEffects.Copy);
                // ドロップが成立したらタイル選択を解除する。配置後の関心は生成されたエンティティ
                // (シーン選択)へ移っており、ブラウザ側の選択を残すと Delete 等の誤操作先になる。
                if (result != DragDropEffects.None)
                {
                    (DataContext as AssetViewModel)?.ClearSelection();
                }
            }
            catch (Exception ex)
            {
                System.Diagnostics.Debug.WriteLine($"[ContentBrowser] Asset drag failed: {ex.Message}");
            }
            finally
            {
                ZenEditor.Core.Services.AssetDragPayload.NotifyDragEnded();
            }
        }

        private void HookScrollRequest()
        {
            if (_hookedVm != null)
            {
                _hookedVm.ScrollToItemRequested -= OnScrollToItem;
                _hookedVm.PropertyChanged -= OnVmPropertyChanged;
                _hookedVm = null;
            }
            if (DataContext is AssetViewModel vm)
            {
                vm.ScrollToItemRequested += OnScrollToItem;
                vm.PropertyChanged += OnVmPropertyChanged;
                _hookedVm = vm;
            }
            ApplyViewMode();
        }

        private readonly ITemplate<Panel?>? _tilePanel;
        private readonly Avalonia.Controls.Templates.IDataTemplate? _tileTemplate;
        private bool _showingList;

        private void OnVmPropertyChanged(object? sender, System.ComponentModel.PropertyChangedEventArgs e)
        {
            if (e.PropertyName == nameof(AssetViewModel.IsListView))
            {
                ApplyViewMode();
            }
        }

        /// <summary>タイル = 既定の仮想化タイルパネル / リスト = 縦の仮想化パネル + 共有の行(AssetRow)。</summary>
        private void ApplyViewMode()
        {
            bool list = _hookedVm?.IsListView == true;
            if (list == _showingList)
            {
                return;
            }
            _showingList = list;
            ZenEditor.Controls.TileView tiles = TilesView;
            tiles.Classes.Set("list", list);
            tiles.ItemsPanel = list
                ? new FuncTemplate<Panel?>(() => new VirtualizingStackPanel())
                : _tilePanel!;
            tiles.ItemTemplate = list ? (Avalonia.Controls.Templates.IDataTemplate)Resources["ListItemTemplate"]! : _tileTemplate;
        }

        private ZenEditor.Controls.TileView TilesView => this.FindControl<ZenEditor.Controls.TileView>("Tiles")!;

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
                // 受理時は e.DragEffects を**上書きしない**(入ってくる値=ドラッグ源の許可集合)。
                // TreeDataGrid の行ドラッグは Move しか許可しないため、ここで Copy に書き換えると
                // 許可外エフェクト=OS が × を出してドロップ不能になる。
                e.DragEffects = accepted ? e.DragEffects : DragDropEffects.None;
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
