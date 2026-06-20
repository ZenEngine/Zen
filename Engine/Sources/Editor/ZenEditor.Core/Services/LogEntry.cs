using System;

namespace ZenEditor.Core.Services
{
    /// <summary>ログの重大度。</summary>
    public enum LogLevel
    {
        Trace,
        Debug,
        Info,
        Warning,
        Error,
    }

    /// <summary>
    /// 1 行分のログ。ソース(Editor / Python / Runtime ...)・カテゴリ・重大度を持ち、
    /// ログウィンドウでのフィルタ/色分けに使う(UE の Output Log 相当)。
    /// </summary>
    public sealed class LogEntry
    {
        public DateTime Time { get; }
        public LogLevel Level { get; }
        public string Category { get; }
        public string Message { get; }
        public string Source { get; }

        public LogEntry(LogLevel level, string message, string category = "", string source = "Editor", DateTime? time = null)
        {
            Level = level;
            Message = message ?? string.Empty;
            Category = category ?? string.Empty;
            Source = source ?? string.Empty;
            Time = time ?? DateTime.Now;
        }
    }
}
