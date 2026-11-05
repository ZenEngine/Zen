using System;
using System.Threading;

namespace ZenEditor.Core.Services
{
    /// <summary>
    /// ある非同期の流れ(1 つの操作)の中で出たログだけを拾う。<see cref="ILogService"/> はプロセスで 1 つなので、購読しただけでは
    /// 同時に動いている別の処理(バックグラウンドのサムネイル生成・別の取り込み)のログも混ざる。拾う範囲を <see cref="AsyncLocal{T}"/> の
    /// 目印で決め、その流れ(と、そこから await / Task.Run で続く処理)で出たログだけを渡す。
    /// </summary>
    public static class LogCapture
    {
        private static readonly AsyncLocal<object?> Current = new();

        /// <summary>今の非同期の流れのログが拾われている途中か(拾う側が別に表示するので、二重に出したくない表示はこれを見る)。</summary>
        public static bool IsCapturing => Current.Value != null;

        /// <summary>
        /// 今の非同期の流れでこれから出るログを <paramref name="sink"/> へ渡す。戻り値を Dispose するまで(呼び出しと同じ流れで Dispose する)。
        /// <paramref name="sink"/> はログを出したスレッドで呼ばれる。
        /// </summary>
        public static IDisposable Begin(ILogService log, Action<LogEntry> sink)
        {
            object token = new();
            void Forward(LogEntry entry)
            {
                if (ReferenceEquals(Current.Value, token))
                {
                    sink(entry);
                }
            }
            object? previous = Current.Value;
            Current.Value = token;
            log.Added += Forward;
            return new Scope(() =>
            {
                log.Added -= Forward;
                Current.Value = previous;
            });
        }

        private sealed class Scope(Action end) : IDisposable
        {
            private Action? _end = end;

            public void Dispose()
            {
                Interlocked.Exchange(ref _end, null)?.Invoke();
            }
        }
    }
}
