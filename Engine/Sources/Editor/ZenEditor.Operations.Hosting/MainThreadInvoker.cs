using System;
using System.Threading;
using System.Threading.Tasks;

namespace ZenEditor.Operations.Hosting
{
    /// <summary>
    /// zen.exe のメインスレッド(Operations.md §6f.3)。エディタの UI スレッドと同じ役割を 1 本の専用スレッドで担い、
    /// <see cref="OperationInvoker"/> が Affinity=Main のハンドラ(アセットを書く op)をここで走らせる。
    /// await の継続もこのスレッドへ戻るので、ハンドラの「読む → 変える → 確定」が別スレッドから覗かれない。
    /// Undo の履歴(作ったスレッド以外からの変更を拒否する)や AssetManager(UI スレッド前提)は、このスレッドの上で作って使う。
    /// </summary>
    public sealed class MainThreadInvoker : IMainThreadInvoker, IDisposable
    {
        private readonly SingleThreadSynchronizationContext _context;

        /// <param name="onFault">Post された継続が投げて誰も受け取らなかった例外の届け先(発生時・メインスレッド上)。null = <see cref="Fault"/> に残すだけ。</param>
        public MainThreadInvoker(string threadName = "ZenMainThread", Action<Exception>? onFault = null)
        {
            _context = new SingleThreadSynchronizationContext(threadName);
            if (onFault != null)
            {
                _context.Faulted += onFault;
            }
        }

        /// <summary>メインスレッドの managed id(「今そのスレッドに居るか」の検査用)。</summary>
        public int ThreadId => _context.ThreadId;

        /// <summary>メインスレッドへ継続を戻すための文脈(別スレッドから Post する用)。</summary>
        public SynchronizationContext SynchronizationContext => _context;

        /// <summary>
        /// メインスレッドで <paramref name="func"/> を開始し、その完了を返す。開始前(投入時と、キューで待ったあとの開始直前)に取り消されていれば走らせない
        /// (走り出したあとの取り消しはハンドラ自身が <c>OperationContext.Cancellation</c> で見る。途中で切ると「検査 → 書き換え → 確定」が半端に残る)。
        /// </summary>
        public Task<T> InvokeAsync<T>(Func<Task<T>> func, CancellationToken cancellation)
        {
            cancellation.ThrowIfCancellationRequested();
            return _context.Run(() =>
            {
                // メインスレッドが他の処理で塞がっていた間に timeout / 取り消しが来ていれば、ここで止める(期限切れの書き込みを成功にしない)。
                cancellation.ThrowIfCancellationRequested();
                return func();
            });
        }

        /// <summary>メインスレッドで同期処理を走らせて結果を返す(サービスの生成など、await しない区間用)。</summary>
        public Task<T> RunAsync<T>(Func<T> func) => _context.Run(() => Task.FromResult(func()));

        /// <summary>メインスレッドの上で投げられて誰も受け取らなかった最初の例外(無ければ null)。</summary>
        public Exception? Fault => _context.Fault;

        public void Dispose() => _context.Dispose();
    }
}
