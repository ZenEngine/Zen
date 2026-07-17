using System;
using System.Collections.Generic;
using System.Linq;
using System.Text;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Controls.Selection;
using Avalonia.Input;
using Avalonia.Interactivity;
using Avalonia.Threading;
using Avalonia.VisualTree;
using ZenEditor.App.ViewModels;
using ZenEditor.Core.Services;

namespace ZenEditor.App.Views
{
    public partial class LogPanelView : UserControl
    {
        private LogPanelViewModel? _vm;

        public LogPanelView()
        {
            InitializeComponent();
            DataContextChanged += OnDataContextChanged;
            // Ctrl+C で選択行をコピー(ListBox は既定でコピーを持たないため code-behind で拾う)。
            List.KeyDown += OnListKeyDown;
            // ドラッグで複数行を範囲選択する(ListBox 既定はクリック+Ctrl/Shift のみ)。press は
            // ListBoxItem が Handled にするため tunnel で先に拾い、選択自体は既定動作に任せる。
            List.AddHandler(PointerPressedEvent, OnListPointerPressed, RoutingStrategies.Tunnel);
            List.AddHandler(PointerMovedEvent, OnListPointerMoved, RoutingStrategies.Tunnel);
            List.AddHandler(PointerReleasedEvent, OnListPointerReleased, RoutingStrategies.Tunnel);
            // ↑↓ でコンソール入力履歴を辿る。サジェストのドロップダウンより先に判定したいので tunnel。
            CommandBox.AddHandler(KeyDownEvent, OnCommandKeyDown, RoutingStrategies.Tunnel);
        }

        // ドロップダウンが閉じているときだけ ↑↓ を履歴ナビゲーションに使う(開いていれば候補選択に譲る)。
        private void OnCommandKeyDown(object? sender, KeyEventArgs e)
        {
            if (_vm is null || CommandBox.IsDropDownOpen)
            {
                return;
            }
            if (e.Key == Key.Up)
            {
                _vm.HistoryPrevious();
                AfterHistoryRecall();
                e.Handled = true;
            }
            else if (e.Key == Key.Down)
            {
                _vm.HistoryNext();
                AfterHistoryRecall();
                e.Handled = true;
            }
        }

        // 履歴で差し替えた後: ドロップダウンを開かせず、キャレットを末尾へ置く(テキスト反映後に実行)。
        private void AfterHistoryRecall() => Dispatcher.UIThread.Post(() =>
        {
            CommandBox.IsDropDownOpen = false;
            if (CommandBox.GetVisualDescendants().OfType<TextBox>().FirstOrDefault() is { } inner)
            {
                inner.CaretIndex = inner.Text?.Length ?? 0;
            }
        }, DispatcherPriority.Render);

        private void OnDataContextChanged(object? sender, System.EventArgs e)
        {
            if (_vm != null)
            {
                _vm.ScrollToEndRequested -= ScrollToEnd;
            }
            _vm = DataContext as LogPanelViewModel;
            if (_vm != null)
            {
                _vm.ScrollToEndRequested += ScrollToEnd;
            }
        }

        private void ScrollToEnd()
        {
            // レイアウト確定後に末尾へ。
            Dispatcher.UIThread.Post(() =>
            {
                int count = List.ItemCount;
                if (count > 0)
                {
                    List.ScrollIntoView(count - 1);
                }
            }, DispatcherPriority.Background);
        }

        // ===== ドラッグ範囲選択 =====
        // 同一行内のドラッグは SelectableTextBlock の部分選択に任せ、行境界を越えた時点で
        // 複数行の範囲選択へ切り替える(部分選択とドラッグ複数行選択の両立)。

        private int _dragAnchorIndex = -1;
        private int _dragLastIndex = -1;
        private bool _dragSelecting;
        private bool _dragMultiRow;
        private SelectableTextBlock? _dragTextBlock;

        private void OnListPointerPressed(object? sender, PointerPressedEventArgs e)
        {
            _dragSelecting = false;
            _dragMultiRow = false;
            if (!e.GetCurrentPoint(List).Properties.IsLeftButtonPressed
                || e.KeyModifiers.HasFlag(KeyModifiers.Control)
                || e.KeyModifiers.HasFlag(KeyModifiers.Shift))
            {
                return; // Ctrl/Shift クリックは ListBox 既定の複数選択操作に譲る。
            }
            _dragAnchorIndex = IndexUnderPointer(e.GetPosition(List));
            _dragLastIndex = _dragAnchorIndex;
            _dragSelecting = _dragAnchorIndex >= 0; // スクロールバー等の行外 press では開始しない。
            // 本文テキスト上の press なら覚えておく(複数行へ切り替えるとき部分選択を消すため)。
            _dragTextBlock = (e.Source as Visual)?.FindAncestorOfType<SelectableTextBlock>(includeSelf: true);
        }

        private void OnListPointerMoved(object? sender, PointerEventArgs e)
        {
            if (!_dragSelecting)
            {
                return;
            }
            if (!e.GetCurrentPoint(List).Properties.IsLeftButtonPressed)
            {
                _dragSelecting = false;
                _dragMultiRow = false;
                return;
            }

            Point position = e.GetPosition(List);
            int index = IndexUnderPointer(position);
            bool autoScroll = false;
            if (index < 0)
            {
                // リストの上下端を越えたら1行ずつオートスクロールしながら選択を伸ばす。
                if (position.Y < 0 && _dragLastIndex > 0)
                {
                    index = _dragLastIndex - 1;
                    autoScroll = true;
                }
                else if (position.Y > List.Bounds.Height && _dragLastIndex < List.ItemCount - 1)
                {
                    index = _dragLastIndex + 1;
                    autoScroll = true;
                }
                else
                {
                    return;
                }
            }

            if (!_dragMultiRow)
            {
                if (index == _dragAnchorIndex)
                {
                    return; // 同一行内=部分選択のドラッグ。行選択には介入しない。
                }
                // 行境界を越えた: 複数行の範囲選択へ切り替える。部分選択のドラッグはポインタを
                // List へ奪って止め、出かかった選択を消す。Ctrl+C が行コピーへ向くようフォーカスも移す。
                _dragMultiRow = true;
                e.Pointer.Capture(List);
                _dragTextBlock?.ClearSelection();
                List.Focus();
            }

            if (autoScroll)
            {
                List.ScrollIntoView(index);
            }
            if (index == _dragLastIndex)
            {
                return;
            }
            _dragLastIndex = index;
            SelectRange(_dragAnchorIndex, index);
        }

        private void OnListPointerReleased(object? sender, PointerReleasedEventArgs e)
        {
            _dragSelecting = false;
            _dragMultiRow = false;
        }

        private void SelectRange(int anchor, int current)
        {
            ISelectionModel selection = List.Selection;
            selection.BeginBatchUpdate();
            selection.Clear();
            selection.SelectRange(Math.Min(anchor, current), Math.Max(anchor, current));
            selection.EndBatchUpdate();
        }

        private int IndexUnderPointer(Point position)
        {
            if (List.InputHitTest(position) is Visual visual
                && visual.FindAncestorOfType<ListBoxItem>(includeSelf: true) is { } item)
            {
                return List.IndexFromContainer(item);
            }
            return -1;
        }

        // ===== コピー(選択行 / 全行) =====

        private void OnListKeyDown(object? sender, KeyEventArgs e)
        {
            if (e.Key == Key.C && e.KeyModifiers.HasFlag(KeyModifiers.Control))
            {
                CopyEntries(List.SelectedItems?.OfType<LogEntry>());
                e.Handled = true;
            }
        }

        private void OnCopySelectedClick(object? sender, RoutedEventArgs e) =>
            CopyEntries(List.SelectedItems?.OfType<LogEntry>());

        private void OnCopyAllClick(object? sender, RoutedEventArgs e) =>
            CopyEntries(List.Items.OfType<LogEntry>());

        /// <summary>ログ行をテキスト化してクリップボードへ(選択順ではなく時刻順)。空なら何もしない。</summary>
        private void CopyEntries(IEnumerable<LogEntry>? entries)
        {
            if (entries is null)
            {
                return;
            }
            var ordered = entries.OrderBy(entry => entry.Time).ToList();
            if (ordered.Count == 0)
            {
                return;
            }

            var text = new StringBuilder();
            foreach (LogEntry entry in ordered)
            {
                text.Append(entry.Time.ToString("HH:mm:ss.fff"));
                text.Append(" [").Append(entry.Level).Append(']');
                if (!string.IsNullOrEmpty(entry.Source))
                {
                    text.Append(" [").Append(entry.Source).Append(']');
                }
                if (!string.IsNullOrEmpty(entry.Category))
                {
                    text.Append(" [").Append(entry.Category).Append(']');
                }
                text.Append(' ').AppendLine(entry.Message);
            }
            _ = TopLevel.GetTopLevel(this)?.Clipboard?.SetTextAsync(text.ToString());
        }
    }
}
