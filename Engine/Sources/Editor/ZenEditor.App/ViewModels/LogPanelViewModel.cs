using System;
using System.Collections.Concurrent;
using System.Collections.Generic;
using System.Collections.ObjectModel;
using System.Linq;
using System.Text;
using System.Threading;
using Avalonia.Threading;
using CommunityToolkit.Mvvm.ComponentModel;
using CommunityToolkit.Mvvm.Input;
using ZenEditor.Core.Services;
using ZenEditor.UI;
using ZenEditor.Ipc;

namespace ZenEditor.App.ViewModels
{
    /// <summary>
    /// ログウィンドウ。<see cref="ILogService"/> を購読し、重大度/検索でフィルタして表示する。
    /// 表示件数を MaxRows に制限してメモリ・描画負荷を抑える。
    /// 下部の入力欄からランタイムのコンソールコマンド(CVar/コマンド)を IPC 経由で実行できる。
    /// </summary>
    public partial class LogPanelViewModel : ObservableObject
    {
        private const int MaxRows = 10000;

        private readonly ILogService _log;
        private readonly RuntimeChannel _channel;
        private readonly IClipboardService _clipboard;

        public ObservableCollection<LogEntry> Entries { get; } = new();

        /// <summary>
        /// ランタイムが接続時に送ってきたコンソールコマンド/CVar 一覧。入力欄の補完候補として使う。
        /// 未接続なら空。再接続のたびに差し替える。
        /// </summary>
        public ObservableCollection<ConsoleCommandInfo> Commands { get; } = new();

        // フィルタは LogLevelFilter(閾値)。All=全部・その他は「その level 以上」。
        // NoLogging(全止め番兵)は UI に出さない。All は Trace と同値なので重複させず 1 つだけ載せる。
        public IReadOnlyList<LogLevelFilter> Levels { get; } = new[]
        {
            LogLevelFilter.All,
            LogLevelFilter.Debug,
            LogLevelFilter.Info,
            LogLevelFilter.Warning,
            LogLevelFilter.Error,
            LogLevelFilter.Fatal,
        };

        [ObservableProperty] public partial LogLevelFilter MinLevel { get; set; } = LogLevelFilter.All;
        [ObservableProperty] public partial string Search { get; set; } = string.Empty;
        [ObservableProperty] public partial bool AutoScroll { get; set; } = true;

        /// <summary>時刻カラムの表示。既定は非表示で、ツールバーのチェックで切り替える。</summary>
        [ObservableProperty] public partial bool ShowTimestamp { get; set; } = false;

        /// <summary>コンソール入力欄のテキスト(Enter でランタイムへ送信)。</summary>
        [ObservableProperty] public partial string CommandInput { get; set; } = string.Empty;

        // ===== コンソール入力履歴(エディタローカル。ランタイムのヒストリーとは同期しない) =====
        private const int MaxHistory = 200;
        private readonly List<string> _history = new();
        private int _historyIndex;              // _history.Count = 未確定の下書き位置(履歴の末尾より後ろ)
        private string _draft = string.Empty;   // 履歴を辿り始める前に入力していた下書き

        /// <summary>新規追加で(AutoScroll 時に)末尾へスクロールさせるための通知。View が購読する。</summary>
        public event Action? ScrollToEndRequested;

        public LogPanelViewModel(ILogService log, RuntimeChannel channel, IClipboardService clipboard)
        {
            _log = log;
            _channel = channel;
            _clipboard = clipboard;
            Rebuild();
            _log.Added += OnAdded;
            _log.Cleared += OnCleared;
            _channel.On<ZenEditor.Generated.Cpp.ConsoleCatalogMsgReader>(OnConsoleCatalog);
        }

        // 接続時に届くカタログで補完候補を差し替える(ソケット読みスレッド → UI スレッドへマーシャリング)。
        private void OnConsoleCatalog(ZenEditor.Generated.Cpp.ConsoleCatalogMsgReader catalog)
        {
            var commands = new List<ConsoleCommandInfo>(catalog.Entries.Length);
            foreach (ZenEditor.Generated.Cpp.ConsoleCatalogEntryItem entry in catalog.Entries)
            {
                commands.Add(new ConsoleCommandInfo(
                    entry.Kind == 1, entry.ValueType, entry.Name, entry.Help, entry.Value));
            }
            Dispatcher.UIThread.Post(() =>
            {
                Commands.Clear();
                foreach (ConsoleCommandInfo command in commands)
                {
                    Commands.Add(command);
                }
            });
        }

        // ===== MPSC バッチ反映 =====
        // 生産者(TCP 受信スレッド/エディタ内ログ)は lock-free キューへ積むだけで、UI スレッドへの
        // Post は「未スケジュール時に 1 回」だけ(コアレス)。旧実装の「1 行 = 1 Post + Entries.RemoveAt(0)」は
        // ログバースト(数万行)で UI ディスパッチャが圧殺されてエディタごと固まる。
        private readonly ConcurrentQueue<LogEntry> _pending = new();
        private int _drainScheduled; // 0/1(Interlocked)

        private void OnAdded(LogEntry e)
        {
            _pending.Enqueue(e);
            if (Interlocked.CompareExchange(ref _drainScheduled, 1, 0) == 0)
            {
                Dispatcher.UIThread.Post(DrainPending, DispatcherPriority.Background);
            }
        }

        private void DrainPending()
        {
            Interlocked.Exchange(ref _drainScheduled, 0); // ここ以降の Enqueue は次の Post を立てる

            // まずフィルタ済みの追加分をローカルへ集める(バーストでも UI 反映は 1 パス)。
            List<LogEntry>? drained = null;
            while (_pending.TryDequeue(out LogEntry? e))
            {
                if (e != null && Passes(e))
                {
                    (drained ??= new List<LogEntry>()).Add(e);
                }
            }
            if (drained == null)
            {
                return;
            }

            if (drained.Count >= MaxRows)
            {
                // バーストが上限を超えた: どうせ全部入れ替わるので Clear + 末尾 MaxRows だけを一括反映
                // (RemoveAt(0) の O(n) シフトを数万回やらない)。
                Entries.Clear();
                for (int i = drained.Count - MaxRows; i < drained.Count; ++i)
                {
                    Entries.Add(drained[i]);
                }
            }
            else
            {
                foreach (LogEntry e in drained)
                {
                    Entries.Add(e);
                }
                while (Entries.Count > MaxRows)
                {
                    Entries.RemoveAt(0);
                }
            }

            if (AutoScroll)
            {
                ScrollToEndRequested?.Invoke();
            }
        }

        private void OnCleared() => Dispatcher.UIThread.Post(() =>
        {
            while (_pending.TryDequeue(out _)) { } // クリア前に積まれた行は捨てる
            Entries.Clear();
        });

        partial void OnMinLevelChanged(LogLevelFilter value) => Rebuild();
        partial void OnSearchChanged(string value) => Rebuild();

        // level >= 閾値のものだけ通す(All=Trace=全通し、NoLogging=全止め)。C++ 側 IsSuppressed と同じ規約。
        private bool PassesLevel(LogLevel level) =>
            MinLevel != LogLevelFilter.NoLogging && (int)level >= (int)MinLevel;

        private bool Passes(LogEntry e)
        {
            if (!PassesLevel(e.Level))
            {
                return false;
            }
            if (string.IsNullOrEmpty(Search))
            {
                return true;
            }
            return e.Message.Contains(Search, StringComparison.OrdinalIgnoreCase) ||
                   e.Category.Contains(Search, StringComparison.OrdinalIgnoreCase) ||
                   e.Source.Contains(Search, StringComparison.OrdinalIgnoreCase);
        }

        private void Rebuild()
        {
            Entries.Clear();
            foreach (LogEntry e in _log.Snapshot())
            {
                if (e != null && Passes(e))
                {
                    Entries.Add(e);
                }
            }
            if (AutoScroll)
            {
                ScrollToEndRequested?.Invoke();
            }
        }

        [RelayCommand]
        private void Clear() => _log.Clear();

        // ===== コピー(選択行 / 全行) =====

        /// <summary>ログ行をテキスト化してクリップボードへ(選択順ではなく時刻順)。空なら何もしない。</summary>
        public void CopyEntries(IEnumerable<LogEntry>? entries)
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
            _ = _clipboard.SetTextAsync(text.ToString());
        }

        /// <summary>表示中(フィルタ後)の全行をコピーする。</summary>
        public void CopyAll() => CopyEntries(Entries);

        /// <summary>
        /// 入力欄のコマンドをランタイムへ送って実行する(例: "viewport.viewmode 2")。
        /// 実行結果はランタイムのログ転送で Output Log に戻ってくる。
        /// </summary>
        [RelayCommand]
        private void SubmitCommand()
        {
            string command = CommandInput?.Trim() ?? string.Empty;
            if (command.Length == 0)
            {
                return;
            }
            // 宛先 = 操作対象(シェルフで選んだランタイム。既定は編集ビューポート)。
            RuntimeTarget? target = _channel.OperationTarget;
            string prefix = target == null || target.IsEditorViewport ? string.Empty : $"[{target.DisplayName}] ";
            _log.Log(LogLevel.Info, $"> {prefix}{command}", "LogConsole", "Editor"); // エコーバック
            _ = _channel.SendConsoleCommandAsync(target, command);

            // 履歴へ追加(直前と同一なら重複させない)。
            if (_history.Count == 0 || _history[^1] != command)
            {
                _history.Add(command);
                while (_history.Count > MaxHistory)
                {
                    _history.RemoveAt(0);
                }
            }
            _historyIndex = _history.Count;
            _draft = string.Empty;

            CommandInput = string.Empty;
        }

        /// <summary>↑: 1つ前のコマンドを呼び戻す(先頭で止まる)。View から呼ぶ。</summary>
        public void HistoryPrevious()
        {
            if (_history.Count == 0)
            {
                return;
            }
            if (_historyIndex == _history.Count)
            {
                _draft = CommandInput ?? string.Empty; // 下書きを退避(↓で戻れるように)
            }
            if (_historyIndex > 0)
            {
                _historyIndex--;
                CommandInput = _history[_historyIndex];
            }
        }

        /// <summary>↓: 1つ後のコマンドへ。末尾を越えたら退避した下書きに戻る。View から呼ぶ。</summary>
        public void HistoryNext()
        {
            if (_historyIndex >= _history.Count)
            {
                return;
            }
            _historyIndex++;
            CommandInput = _historyIndex == _history.Count ? _draft : _history[_historyIndex];
        }
    }
}
