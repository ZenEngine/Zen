using System;
using System.Collections.Generic;

namespace ZenEditor.Core.Services
{
    /// <summary>リングバッファ式の <see cref="ILogService"/> 実装。スレッドセーフ。</summary>
    public sealed class LogService : ILogService
    {
        private readonly object _gate = new();
        private readonly Queue<LogEntry> _buffer = new();

        public int Capacity { get; }

        public LogService(int capacity = 10000) => Capacity = capacity;

        public IReadOnlyList<LogEntry> Snapshot()
        {
            lock (_gate)
            {
                return new List<LogEntry>(_buffer);
            }
        }

        public void Log(LogEntry entry)
        {
            lock (_gate)
            {
                _buffer.Enqueue(entry);
                while (_buffer.Count > Capacity)
                {
                    _buffer.Dequeue();
                }
            }
            Added?.Invoke(entry);
        }

        public void Log(LogLevel level, string message, string category = "", string source = "Editor") =>
            Log(new LogEntry(level, message, category, source));

        public void Clear()
        {
            lock (_gate)
            {
                _buffer.Clear();
            }
            Cleared?.Invoke();
        }

        public event Action<LogEntry>? Added;
        public event Action? Cleared;
    }
}
