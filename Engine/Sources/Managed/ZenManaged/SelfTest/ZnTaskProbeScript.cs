using System.Numerics;

namespace ZenManaged.SelfTest;

/// <summary>
/// ヘッドレステスト(ScriptingTests)用: ZnTask の各プリミティブを順に通過し、進捗を transform.X へ刻む。
/// シーケンス: NextFrame → X=1 → Delay(0.09s) → X=2 → WaitUntil(X>=100 を外部が設定) → X=3。
/// 完了/キャンセル時は finally で Y=99(finally が走ること=キャンセル注入の証明)。
/// </summary>
[Component]
public sealed class ZnTaskProbeScript : Component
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
        try
        {
            await ZnTask.NextFrame();
            SetX(1.0f);
            await ZnTask.Delay(0.09f);
            SetX(2.0f);
            await ZnTask.WaitUntil(() => ReadX() >= 100.0f);
            SetX(3.0f);
        }
        finally
        {
            SetY(99.0f);
        }
    }

    private float ReadX()
        => Entity.GetLocalTransform(out Vector3 p, out _, out _) ? p.X : 0.0f;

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

/// <summary>
/// ヘッドレステスト用: 無限ループタスク(毎フレーム X+=1)。detach で自動キャンセルされ、
/// finally が Y=99 を刻む(寿命バインドの証明)。
/// </summary>
[Component]
public sealed class ZnTaskLoopProbeScript : Component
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
        try
        {
            while (true)
            {
                await ZnTask.NextFrame();
                if (Entity.GetLocalTransform(out Vector3 p, out Quaternion r, out Vector3 s))
                {
                    Entity.SetLocalTransform(new Vector3(p.X + 1.0f, p.Y, p.Z), r, s);
                }
            }
        }
        finally
        {
            if (Entity.GetLocalTransform(out Vector3 p, out Quaternion r, out Vector3 s))
            {
                Entity.SetLocalTransform(new Vector3(p.X, 99.0f, p.Z), r, s);
            }
        }
    }
}
