namespace ZenManaged.Testing;

/// <summary>
/// ホスト(ネイティブのランタイム)無しで ZnTask を駆動するテスト専用の口(Docs/Design/ZnTask.md §9)。
/// ScriptHost の代わりに位相のポンプとゲーム時計を進める。ゲームコードからは使わない。
/// </summary>
public static class ZnTaskTestHost
{
    private static readonly List<string> _reports = new();

    /// <summary>報告(CancellationIgnored・未観測の失敗など)の記録。</summary>
    public static IReadOnlyList<string> Reports => _reports;

    /// <summary>スケジューラ・スコープ・時計を空の状態に戻し、呼んだスレッドをシミュレーションのスレッドにする。</summary>
    public static void Reset()
    {
        ZnTaskScheduler.SimulationThreadId = 0;
        ZnTaskScheduler.ReportSink = static message => _reports.Add(message);
        SimulationFaults.LogSink = static message => _reports.Add(message);
        ZnTaskScheduler.ResetForTests();
        ZnClock.Game.Reset();
        ZTime.FrameNumber = 0;
        ZTime.Tick = 0;
        _reports.Clear();
        ZnTaskScheduler.SimulationThreadId = Environment.CurrentManagedThreadId;
    }

    /// <summary>1 フレーム進める: ゲーム時計を進め、Update 位相をポンプする(ScriptHost の Update 冒頭と同じ順)。</summary>
    public static void Frame(double deltaSeconds = 1.0 / 60.0)
    {
        ZTime.FrameNumber++;
        ZTime.Tick++;
        ZnClock.Game.Advance(deltaSeconds);
        ZnTaskScheduler.Pump(ZnTaskPhase.Update);
    }

    /// <summary>位相を 1 回ポンプする(時計は進めない)。</summary>
    public static void Pump(ZnTaskPhase phase) => ZnTaskScheduler.Pump(phase);

    /// <summary>プレイ停止と同じ全キャンセル。</summary>
    public static void CancelAll() => ZnTaskScheduler.CancelAll();

    /// <summary>`script.tasks` と同じ内容(スコープの木・生きているタスク・待ち元)。</summary>
    public static string DescribeTasks() => ZnTaskScheduler.DescribeTasks();
}
