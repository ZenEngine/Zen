using System;
using System.Collections.Generic;
using System.Linq;
using System.Threading;

namespace ZenEditor.Core.Services
{
    /// <summary>
    /// <see cref="IProgressService"/> の既定実装(スレッドセーフ)。ハンドルの開始/更新/終了で
    /// <see cref="Changed"/> を発火し、ホストが <see cref="ActiveOperations"/> を再取得して表示する。
    /// 「最後に更新された順」を保つため、更新のたびに末尾へ並べ替える(ホストは末尾=最新を主表示にできる)。
    /// </summary>
    public sealed class ProgressService : IProgressService
    {
        private readonly object _lock = new();
        private readonly List<ProgressSnapshot> _active = new(); // 末尾が最新更新

        public event Action? Changed;

        public IReadOnlyList<ProgressSnapshot> ActiveOperations
        {
            get { lock (_lock) { return _active.ToArray(); } }
        }

        public IProgressHandle Begin(string title)
        {
            var handle = new Handle(this, Guid.NewGuid(), title);
            lock (_lock)
            {
                _active.Add(new ProgressSnapshot(handle.Id, title, string.Empty, 0, 0));
            }
            Changed?.Invoke();
            return handle;
        }

        private void Update(Guid id, string title, string status, int current, int total)
        {
            lock (_lock)
            {
                _active.RemoveAll(s => s.Id == id); // 末尾へ付け替え(最新更新順を維持)
                _active.Add(new ProgressSnapshot(id, title, status, current, total));
            }
            Changed?.Invoke();
        }

        private void End(Guid id)
        {
            bool removed;
            lock (_lock)
            {
                removed = _active.RemoveAll(s => s.Id == id) > 0;
            }
            if (removed)
            {
                Changed?.Invoke();
            }
        }

        private sealed class Handle : IProgressHandle
        {
            private readonly ProgressService _owner;
            private readonly string _title;
            private int _disposed;

            public Guid Id { get; }

            public Handle(ProgressService owner, Guid id, string title)
            {
                _owner = owner;
                Id = id;
                _title = title;
            }

            public void Report(string status, int current = 0, int total = 0)
            {
                if (Volatile.Read(ref _disposed) == 0)
                {
                    _owner.Update(Id, _title, status, current, total);
                }
            }

            public void Dispose()
            {
                if (Interlocked.Exchange(ref _disposed, 1) == 0)
                {
                    _owner.End(Id);
                }
            }
        }
    }
}
