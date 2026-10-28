using System.Numerics;

namespace ZenManaged.SelfTest;

/// <summary>
/// ヘッドレステスト用: 位相再開の検証。NextFixedStep ごとに X+=1、NextPreRender ごとに Z+=1
/// (固定ステップ数と PreRender 回数が C++ 側の tick 駆動と一致することを観測する)。
/// </summary>
[Component]
public sealed class ZnTaskPhaseProbeScript : Component
{
    private bool _started;

    public override void OnBeginSimulation()
    {
        if (_started)
        {
            return;
        }
        _started = true;
        FixedLoop().Forget();
        PreRenderLoop().Forget();
    }

    private async ZnTask FixedLoop()
    {
        while (true)
        {
            await ZnTask.NextFixedStep();
            Add(new Vector3(1.0f, 0.0f, 0.0f));
        }
    }

    private async ZnTask PreRenderLoop()
    {
        while (true)
        {
            await ZnTask.NextPreRender();
            Add(new Vector3(0.0f, 0.0f, 1.0f));
        }
    }

    private void Add(in Vector3 delta)
    {
        if (Entity.GetLocalTransform(out Vector3 p, out Quaternion r, out Vector3 s))
        {
            Entity.SetLocalTransform(p + delta, r, s);
        }
    }
}

/// <summary>
/// ヘッドレステスト用: 定常 zero-alloc の実測。NextFrame ループをウォームアップ後、
/// 50 フレーム分のゲームスレッド確保バイト数(GC.GetAllocatedBytesForCurrentThread)を測り、
/// 0 なら Y=1、非 0 なら Y=-1・X=確保バイト数を刻む(プール化のリグレッション検出)。
/// </summary>
[Component]
public sealed class ZnTaskAllocProbeScript : Component
{
    private bool _started;

    public override void OnBeginSimulation()
    {
        if (_started)
        {
            return;
        }
        _started = true;
        Run().Forget();
    }

    private async ZnTask Run()
    {
        for (int i = 0; i < 10; i++) // プール温め+tiering の揺らぎ吸収
        {
            await ZnTask.NextFrame();
        }
        long before = GC.GetAllocatedBytesForCurrentThread();
        for (int i = 0; i < 50; i++)
        {
            await ZnTask.NextFrame();
        }
        long delta = GC.GetAllocatedBytesForCurrentThread() - before;
        if (Entity.GetLocalTransform(out System.Numerics.Vector3 p, out System.Numerics.Quaternion r,
                out System.Numerics.Vector3 s))
        {
            Entity.SetLocalTransform(
                new System.Numerics.Vector3(delta, delta == 0 ? 1.0f : -1.0f, p.Z), r, s);
        }
    }
}
