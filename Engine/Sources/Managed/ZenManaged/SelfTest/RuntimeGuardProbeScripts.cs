using System.Numerics;
using System.Runtime;
using System.Runtime.CompilerServices;

namespace ZenManaged.SelfTest;

/// <summary>
/// ヘッドレステスト(ScriptingTests)用: 今の .NET ランタイムの設定を transform へ刻む。
/// X = カルチャが地域に依存しないか(1/0)、Y = サーバーの GC か(1/0)、Z = GC の遅延モード(GCLatencyMode の値)。
/// </summary>
[Component]
public sealed class RuntimeSettingsProbeScript : Component
{
    public override void OnEnable()
        => RuntimeGuardProbe.Set(Entity,
            RuntimeRequirements.IsCultureInvariant ? 1.0f : 0.0f,
            GCSettings.IsServerGC ? 1.0f : 0.0f,
            (float)GCSettings.LatencyMode);
}

/// <summary>
/// ヘッドレステスト用: 例外で終わった Task を誰も見ずに捨て、GC とファイナライザを回す
/// (ファイナライザのスレッドで「観測されない Task の例外」が起き、エンジンのログへ届くはず)。
/// </summary>
[Component]
public sealed class UnobservedTaskProbeScript : Component
{
    public const string Marker = "unobserved-task-probe";
    private int _enables;

    public override void OnEnable()
    {
        _enables++;
        RuntimeGuardProbe.SetX(Entity, _enables);
        DropFaultedTask();
        GC.Collect();
        GC.WaitForPendingFinalizers();
        GC.Collect();
        GC.WaitForPendingFinalizers();
    }

    [MethodImpl(MethodImplOptions.NoInlining)]
    private static void DropFaultedTask()
    {
        Task task = Task.Run(static () => throw new InvalidOperationException(Marker));
        ((IAsyncResult)task).AsyncWaitHandle.WaitOne(); // 結果(例外)は見ない
    }
}

/// <summary>ヘッドレステスト用: 別のスレッドで例外を捕まえずに投げる(プロセスが落ちる。death test の子だけで使う)。</summary>
[Component]
public sealed class UnhandledExceptionProbeScript : Component
{
    public const string Marker = "unhandled-exception-probe";

    public override void OnEnable()
    {
        var thread = new Thread(static () => throw new InvalidOperationException(Marker));
        thread.Start();
        thread.Join();
    }
}

/// <summary>
/// ヘッドレステスト用: 他のスレッドで完了する Task を await する(ZnTask ではない await)。
/// 完了させた時点では続きが走っていないこと(Y = 1、走っていたら -1)と、続きがシミュレーションのスレッドで
/// 走ったこと(X = 1、他のスレッドなら -1)を刻む。開始は 1 回だけ(play の再開で OnEnable が再び来ても始め直さない)。
/// </summary>
[Component]
public sealed class SyncContextProbeScript : Component
{
    private bool _started;
    private bool _resumed;

    public override void OnEnable()
    {
        if (_started)
        {
            return;
        }
        _started = true;
        int simulationThread = Environment.CurrentManagedThreadId;
        var source = new TaskCompletionSource();
        AwaitOnGameThread(source.Task, simulationThread);
        var completer = new Thread(() => source.SetResult());
        completer.Start();
        completer.Join();
        RuntimeGuardProbe.SetY(Entity, _resumed ? -1.0f : 1.0f);
    }

    private async void AwaitOnGameThread(Task task, int simulationThread)
    {
        await task;
        _resumed = true;
        float x = Environment.CurrentManagedThreadId == simulationThread ? 1.0f : -1.0f;
        if (x > 0.0f)
        {
            RuntimeGuardProbe.SetX(Entity, x);
        }
    }
}

internal static class RuntimeGuardProbe
{
    internal static void Set(Entity entity, float x, float y, float z)
    {
        if (entity.GetLocalTransform(out _, out Quaternion r, out Vector3 s))
        {
            entity.SetLocalTransform(new Vector3(x, y, z), r, s);
        }
    }

    internal static void SetX(Entity entity, float x)
    {
        if (entity.GetLocalTransform(out Vector3 p, out Quaternion r, out Vector3 s))
        {
            entity.SetLocalTransform(new Vector3(x, p.Y, p.Z), r, s);
        }
    }

    internal static void SetY(Entity entity, float y)
    {
        if (entity.GetLocalTransform(out Vector3 p, out Quaternion r, out Vector3 s))
        {
            entity.SetLocalTransform(new Vector3(p.X, y, p.Z), r, s);
        }
    }
}
