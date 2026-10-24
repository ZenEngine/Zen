namespace ZenManaged;

/// <summary>
/// シミュレーションの異常の報告口(Docs/Design/StateMachine.md §5.11)。状態機械の Faulted のように、
/// 「ゲームは動き続けるが、そのままでは検証を合格にしてはいけない」異常をここへ出す。
/// <para>報告はエラーログに出し、実行中のプレイテスト(<c>playtest.run</c>)は失敗になる。報告は取り消せない
/// (Restart などで回復しても、起きたことは記録に残る)。状態機械専用ではない(どのモジュールも使える)。</para>
/// </summary>
public static class SimulationFaults
{
    /// <summary>報告 1 件。</summary>
    public readonly record struct Fault(ulong Tick, string Subject, string Detail);

    private const int Capacity = 64;
    private static readonly Queue<Fault> _recent = new();

    /// <summary>これまでの報告の総数(プレイテストは開始時の値と比べて、実行中の報告を数える)。</summary>
    public static long Count { get; private set; }

    /// <summary>直近の報告(最大 64 件)。</summary>
    public static IReadOnlyCollection<Fault> Recent => _recent;

    /// <summary>
    /// ログの出口(既定はネイティブのエラーログ)。テストなどホストの無い環境で差し替える。
    /// </summary>
    internal static Action<string> LogSink = static message => Native.LogError(message);

    /// <summary>異常を報告する。<paramref name="subject"/> は何が(例: <c>Player.StateMachine</c>)、<paramref name="detail"/> は理由と経緯。</summary>
    public static void Report(string subject, string detail)
    {
        var fault = new Fault(ZTime.Tick, subject, detail);
        if (_recent.Count == Capacity)
        {
            _recent.Dequeue();
        }
        _recent.Enqueue(fault);
        Count++;
        LogSink($"[SimulationFault] {subject}: {detail}");
    }

    /// <summary>開始時点の <see cref="Count"/> 以降に報告されたもの(新しいものが後)。</summary>
    public static IEnumerable<Fault> Since(long startCount)
    {
        long skip = Math.Max(0, _recent.Count - (Count - startCount));
        return _recent.Skip((int)skip);
    }
}
