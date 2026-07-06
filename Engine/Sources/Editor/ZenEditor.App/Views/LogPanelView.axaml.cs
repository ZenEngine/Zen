using System.Collections.Generic;
using System.Linq;
using System.Text;
using Avalonia.Controls;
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
