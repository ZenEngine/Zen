using System.Threading;

namespace ZenEditor.Reflection
{
    /// <summary>
    /// 動的オブジェクト(<see cref="ZnObject"/>)の同一性。参照値やランタイム proxy の対応付けに使う。
    /// プロセス内で単調増加する 64bit。0 は無効(null 参照)。
    /// </summary>
    public readonly record struct ObjectId(ulong Value)
    {
        private static ulong _counter;

        public bool IsValid => Value != 0;

        public static readonly ObjectId None = new(0);

        /// <summary>新しい一意 Id を発行する(プロセス内・スレッドセーフ)。</summary>
        public static ObjectId New() => new(Interlocked.Increment(ref _counter));

        public override string ToString() => $"#{Value}";
    }
}
