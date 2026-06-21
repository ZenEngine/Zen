using System.Threading;

namespace ZenEditor.Reflection.Runtime
{
    /// <summary>
    /// リモートオブジェクトのインスタンス ID を払い出す。Capcom 規約に倣い **ツール生成は正の ID**。
    /// (ランタイム生成は負の ID で、これはランタイム側が割り当てて通知してくる。)
    /// </summary>
    public sealed class InstanceIdAllocator
    {
        private long _nextToolId;

        /// <summary>新しいツール側 ID(正・単調増加)を発行する。</summary>
        public long NextToolId() => Interlocked.Increment(ref _nextToolId);
    }
}
