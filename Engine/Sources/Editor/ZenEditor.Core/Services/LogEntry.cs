using System;

namespace ZenEditor.Core.Services
{
    /// <summary>
    /// ログメッセージの重大度。数値が大きいほど重大。**C++ <c>zen::LogLevel</c> と値・順序を一致させる**
    /// (ランタイム→エディタのログ転送でそのままキャストできる)。
    /// </summary>
    public enum LogLevel
    {
        Trace = 0,
        Debug,
        Info,
        Warning,
        Error,
        Fatal,
    }

    /// <summary>
    /// ログの表示閾値(メッセージ重大度ではない)。<c>level &gt;= filter</c> のものだけ通す。
    /// <see cref="All"/>=全部通す・<see cref="NoLogging"/>=全部止める。閾値部分は <see cref="LogLevel"/> と
    /// 値を揃える(素の数値比較で判定できる)。**C++ <c>zen::LogLevelFilter</c> と一致**。
    /// </summary>
    public enum LogLevelFilter
    {
        Trace = 0,
        Debug,
        Info,
        Warning,
        Error,
        Fatal,
        NoLogging,   // 何も出さない(最上位より上の番兵)
        All = Trace, // 全部通す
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
