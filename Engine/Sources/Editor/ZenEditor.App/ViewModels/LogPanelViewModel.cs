using System;
using System.Collections.ObjectModel;
using Avalonia.Threading;
using CommunityToolkit.Mvvm.ComponentModel;
using CommunityToolkit.Mvvm.Input;
using ZenEditor.Core.Services;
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

        public ObservableCollection<LogEntry> Entries { get; } = new();

        // フィルタは LogLevelFilter(閾値)。All=全部・NoLogging=止める・その他は「その level 以上」。
        public Array Levels { get; } = Enum.GetValues(typeof(LogLevelFilter));

        [ObservableProperty] public partial LogLevelFilter MinLevel { get; set; } = LogLevelFilter.All;
        [ObservableProperty] public partial string Search { get; set; } = string.Empty;
        [ObservableProperty] public partial bool AutoScroll { get; set; } = true;

        /// <summary>コンソール入力欄のテキスト(Enter でランタイムへ送信)。</summary>
        [ObservableProperty] public partial string CommandInput { get; set; } = string.Empty;

        /// <summary>新規追加で(AutoScroll 時に)末尾へスクロールさせるための通知。View が購読する。</summary>
        public event Action? ScrollToEndRequested;

        public LogPanelViewModel(ILogService log, RuntimeChannel channel)
        {
            _log = log;
            _channel = channel;
            Rebuild();
            _log.Added += OnAdded;
            _log.Cleared += OnCleared;
        }

        private void OnAdded(LogEntry e) => Dispatcher.UIThread.Post(() =>
        {
            if (!Passes(e))
            {
                return;
            }
            Entries.Add(e);
            while (Entries.Count > MaxRows)
            {
                Entries.RemoveAt(0);
            }
            if (AutoScroll)
            {
                ScrollToEndRequested?.Invoke();
            }
        });

        private void OnCleared() => Dispatcher.UIThread.Post(Entries.Clear);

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
                if (Passes(e))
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

        /// <summary>
        /// 入力欄のコマンドをランタイムへ送って実行する(例: "r.DebugView 1")。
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
            _log.Log(LogLevel.Info, $"> {command}", "Console", "Editor"); // エコーバック
            _ = _channel.SendConsoleCommandAsync(command);
            CommandInput = string.Empty;
        }
    }
}
