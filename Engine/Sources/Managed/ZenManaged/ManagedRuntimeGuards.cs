using System.Globalization;
using System.Runtime;

namespace ZenManaged;

/// <summary>
/// ゲームが前提にする .NET ランタイムの設定(ZenManaged.csproj → runtimeconfig.json)を Boot で確かめ、
/// ゲーム中の GC を低遅延のモードにする。食い違えば Boot を失敗させる(違う設定のまま黙って動かさない)。
/// </summary>
internal static class RuntimeRequirements
{
    /// <summary>
    /// 前提を満たしているか。<paramref name="invariantGlobalization"/> = 地域に依存しないカルチャ、
    /// <paramref name="serverGc"/> = サーバーの GC、<paramref name="latencyMode"/> = 低遅延を要求した後の実際の遅延モード
    /// (バックグラウンドの GC が無効だと要求が効かない)。満たさなければ理由、満たせば null。
    /// </summary>
    internal static string? Check(bool invariantGlobalization, bool serverGc, GCLatencyMode latencyMode)
    {
        if (!invariantGlobalization)
        {
            return "カルチャが地域に依存しないモード(System.Globalization.Invariant)ではありません";
        }
        if (serverGc)
        {
            return "サーバーの GC(System.GC.Server)で起動しています";
        }
        if (latencyMode != GCLatencyMode.SustainedLowLatency)
        {
            return $"GC を低遅延のモードにできません(実際は {latencyMode}。System.GC.Concurrent が無効の可能性)";
        }
        return null;
    }

    /// <summary>Boot で 1 回。GC を低遅延のモードにしてから、今のランタイムの設定を確かめる。</summary>
    internal static string? ApplyAndCheck()
    {
        GCSettings.LatencyMode = GCLatencyMode.SustainedLowLatency;
        bool invariant = AppContext.TryGetSwitch("System.Globalization.Invariant", out bool enabled) && enabled;
        return Check(invariant, GCSettings.IsServerGC, GCSettings.LatencyMode);
    }

    /// <summary>今のカルチャが地域に依存しないか(テストの観測用)。</summary>
    internal static bool IsCultureInvariant => CultureInfo.CurrentCulture.Equals(CultureInfo.InvariantCulture);
}

/// <summary>
/// 境界の外(スレッドプール・ファイナライザ)で起きた C# の異常をエンジンのログへ届ける。
/// 捕まえていない例外はこの後プロセスが落ちるので、ログを書き切ってから戻る。どのスレッドからも呼ばれる。
/// </summary>
internal static class ManagedFaultReporter
{
    private static readonly object _gate = new();
    private static bool _installed;

    /// <summary>Boot で登録する(2 回目以降の Boot では何もしない)。</summary>
    internal static void Install()
    {
        lock (_gate)
        {
            if (_installed)
            {
                return;
            }
            AppDomain.CurrentDomain.UnhandledException += OnUnhandledException;
            TaskScheduler.UnobservedTaskException += OnUnobservedTaskException;
            _installed = true;
        }
    }

    /// <summary>Shutdown で外す(同じプロセスで立て直したとき報告が重ならない)。</summary>
    internal static void Uninstall()
    {
        lock (_gate)
        {
            if (!_installed)
            {
                return;
            }
            AppDomain.CurrentDomain.UnhandledException -= OnUnhandledException;
            TaskScheduler.UnobservedTaskException -= OnUnobservedTaskException;
            _installed = false;
        }
    }

    private static void OnUnhandledException(object? sender, UnhandledExceptionEventArgs e)
    {
        lock (_gate)
        {
            Native.LogErrorAndFlush($"[ManagedFault] 捕まえていない例外(スレッド {Environment.CurrentManagedThreadId}。プロセスを終了します): {e.ExceptionObject}");
        }
    }

    private static void OnUnobservedTaskException(object? sender, UnobservedTaskExceptionEventArgs e)
    {
        lock (_gate)
        {
            Native.LogError($"[ManagedFault] 誰も結果を見なかった Task の例外: {e.Exception}");
        }
    }
}

/// <summary>
/// シミュレーションのスレッドの SynchronizationContext。ZnTask ではない await(<c>Task</c> など)の続きを受け箱にため、
/// 次の進めるフレームの Update の冒頭(ZnTask の再開の直前)にシミュレーションのスレッドで走らせる。
/// 本来の道は ZnTask で、これはすり抜けた続きがスレッドプールでゲームの状態に触るのを防ぐ安全網。
/// </summary>
internal sealed class GameSynchronizationContext : SynchronizationContext
{
    private readonly object _gate = new();
    private readonly int _threadId;
    private List<(SendOrPostCallback Callback, object? State)> _pending = new();
    private List<(SendOrPostCallback Callback, object? State)> _running = new();

    internal GameSynchronizationContext(int threadId) => _threadId = threadId;

    /// <summary>続きを受け箱に積む(どのスレッドからでも)。</summary>
    public override void Post(SendOrPostCallback d, object? state)
    {
        lock (_gate)
        {
            _pending.Add((d, state));
        }
    }

    /// <summary>シミュレーションのスレッドからはその場で実行する。他のスレッドから待つのはデッドロックの元なので拒む。</summary>
    public override void Send(SendOrPostCallback d, object? state)
    {
        if (Environment.CurrentManagedThreadId != _threadId)
        {
            throw new InvalidOperationException("シミュレーションのスレッドの完了を他のスレッドから同期で待つことはできません(Post を使ってください)");
        }
        d(state);
    }

    public override SynchronizationContext CreateCopy() => this;

    /// <summary>
    /// 呼んだ時点までに積まれた続きを走らせる(走らせた中で積まれたものは次のフレーム)。
    /// 続きの例外はログに出して残りを続ける。走らせた数を返す。
    /// </summary>
    internal int Pump()
    {
        lock (_gate)
        {
            (_pending, _running) = (_running, _pending);
        }
        int count = _running.Count;
        foreach ((SendOrPostCallback callback, object? state) in _running)
        {
            try
            {
                callback(state);
            }
            catch (Exception e)
            {
                Native.LogError($"await の続きが例外を投げました: {e}");
            }
        }
        _running.Clear();
        return count;
    }

    /// <summary>まだ走っていない続きを捨てる(ゲームのアセンブリの解放・play の停止・Shutdown)。捨てた数を返す。</summary>
    internal int Discard()
    {
        lock (_gate)
        {
            int count = _pending.Count;
            _pending.Clear();
            return count;
        }
    }
}
