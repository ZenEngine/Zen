using System;
using System.Collections.ObjectModel;
using Avalonia.Threading;
using CommunityToolkit.Mvvm.ComponentModel;
using CommunityToolkit.Mvvm.Input;
using ZenEditor.Core.Services;

namespace ZenEditor.App.ViewModels
{
    /// <summary>
    /// ログウィンドウ。<see cref="ILogService"/> を購読し、重大度/検索でフィルタして表示する。
    /// 表示件数を MaxRows に制限してメモリ・描画負荷を抑える。
    /// </summary>
    public partial class LogPanelViewModel : ObservableObject
    {
        private const int MaxRows = 10000;

        private readonly ILogService _log;

        public ObservableCollection<LogEntry> Entries { get; } = new();

        public Array Levels { get; } = Enum.GetValues(typeof(LogLevel));

        [ObservableProperty] public partial LogLevel MinLevel { get; set; } = LogLevel.Trace;
        [ObservableProperty] public partial string Search { get; set; } = string.Empty;
        [ObservableProperty] public partial bool AutoScroll { get; set; } = true;

        /// <summary>新規追加で(AutoScroll 時に)末尾へスクロールさせるための通知。View が購読する。</summary>
        public event Action? ScrollToEndRequested;

        public LogPanelViewModel(ILogService log)
        {
            _log = log;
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

        partial void OnMinLevelChanged(LogLevel value) => Rebuild();
        partial void OnSearchChanged(string value) => Rebuild();

        private bool Passes(LogEntry e)
        {
            if (e.Level < MinLevel)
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
    }
}
