using System.Numerics;

namespace ZenManaged.SelfTest;

/// <summary>
/// ヘッドレステスト用: 値返し(ZnTask&lt;int&gt;)と WhenAll の検証。
/// ComputeAsync(NextFrame→42)を await して X=42、FromResult(8) を同期 await、
/// WhenAll(Delay 0.02, Delay 0.05) の完了(遅い方)で Y=42+8=50。
/// </summary>
[Component]
public sealed class ZnTaskValueProbeScript : Component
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
        int value = await ComputeAsync();
        SetX(value);
        int inline = await ZnTask.FromResult(8); // 中断なし(インライン完了値)
        await ZnTask.WhenAll(DelayTask(0.02f), DelayTask(0.05f));
        SetY(value + inline);
    }

    private static async ZnTask<int> ComputeAsync()
    {
        await ZnTask.NextFrame();
        return 42;
    }

    private static async ZnTask DelayTask(float seconds) => await ZnTask.Delay(seconds);

    private void SetX(float x)
    {
        if (Entity.GetLocalTransform(out Vector3 p, out Quaternion r, out Vector3 s))
        {
            Entity.SetLocalTransform(new Vector3(x, p.Y, p.Z), r, s);
        }
    }

    private void SetY(float y)
    {
        if (Entity.GetLocalTransform(out Vector3 p, out Quaternion r, out Vector3 s))
        {
            Entity.SetLocalTransform(new Vector3(p.X, y, p.Z), r, s);
        }
    }
}
