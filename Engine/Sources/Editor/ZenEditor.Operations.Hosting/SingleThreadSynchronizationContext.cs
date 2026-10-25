using System;
using System.Collections.Concurrent;
using System.Threading;
using System.Threading.Tasks;

namespace ZenEditor.Operations.Hosting
{
    /// <summary>
    /// 専用スレッド 1 本で Post された処理を順に実行する <see cref="SynchronizationContext"/>(エディタの UI スレッドの代役)。
    /// zen.exe のメインスレッド(<see cref="MainThreadInvoker"/>。Operations.md §6f.3)と、ベンチ(この上でレベルを開き、<c>SceneSyncService</c> に
    /// 解決コンテキストとして渡す = 「重い cook はバックグラウンドへ、結果の送信は UI 文脈へ戻る」というエディタと同じ経路。
    /// EditorPerfMeasurement.md §3.1-3)が使う。
    /// </summary>
    public sealed class SingleThreadSynchronizationContext : SynchronizationContext, IDisposable
    {
        private readonly BlockingCollection<(SendOrPostCallback Callback, object? State)> _queue = new();
        private readonly Thread _thread;

        public SingleThreadSynchronizationContext(string name)
        {
            _thread = new Thread(Loop) { IsBackground = true, Name = name };
            _thread.Start();
        }

        /// <summary>ループスレッドの managed id(このスレッドで走った同期区間 = UI 占有時間の集計に使う)。</summary>
        public int ThreadId => _thread.ManagedThreadId;

        public override void Post(SendOrPostCallback d, object? state) => _queue.Add((d, state));

        public override void Send(SendOrPostCallback d, object? state) =>
            throw new NotSupportedException("同期 Send は使わない(ループスレッドからの再入でデッドロックする)。");

        /// <summary>ループスレッド上で非同期処理を開始し、その完了を返す(await の継続もループスレッドへ戻る)。</summary>
        public Task<T> Run<T>(Func<Task<T>> work)
        {
            var completion = new TaskCompletionSource<T>(TaskCreationOptions.RunContinuationsAsynchronously);
            Post(_ =>
            {
                Task<T> task;
                try
                {
                    task = work();
                }
                catch (Exception e)
                {
                    completion.TrySetException(e);
                    return;
                }
                task.ContinueWith(t =>
                {
                    if (t.IsFaulted)
                    {
                        completion.TrySetException(t.Exception!.InnerExceptions);
                    }
                    else if (t.IsCanceled)
                    {
                        completion.TrySetCanceled();
                    }
                    else
                    {
                        completion.TrySetResult(t.Result);
                    }
                }, TaskScheduler.Default);
            }, null);
            return completion.Task;
        }

        /// <summary>Post された処理が投げた最初の例外(ループは止めない。ベンチはこれがあればその回を失敗にする)。</summary>
        public Exception? Fault { get; private set; }

        /// <summary>Post された処理が投げるたびに(ループスレッド上で)呼ばれる。長寿命のホスト(zen mcp)が発生時に報告する用。</summary>
        public event Action<Exception>? Faulted;

        private void Loop()
        {
            SetSynchronizationContext(this);
            foreach ((SendOrPostCallback callback, object? state) in _queue.GetConsumingEnumerable())
            {
                try
                {
                    callback(state);
                }
                catch (Exception e)
                {
                    Fault ??= e;
                    Faulted?.Invoke(e);
                }
            }
        }

        public void Dispose()
        {
            _queue.CompleteAdding();
        }
    }
}
