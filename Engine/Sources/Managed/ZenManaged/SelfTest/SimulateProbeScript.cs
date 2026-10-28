using System.Numerics;

namespace ZenManaged.SelfTest;

/// <summary>
/// ヘッドレステスト用: OnSimulate(play スコープ async ライフサイクル)の挙動を transform に焼く。
/// position = (OnSimulate 起動回数, ループ反復回数(NextFrame 後), 0)
/// play 停止で待機中の継続はキャンセルされる(ループは黙って止まる)。再開で新しい起動が走る。
/// </summary>
[Component]
public sealed partial class SimulateProbeScript : Component
{
    private int _starts;
    private int _iterations;

    public override async ZnTask OnSimulate(CancellationToken cancellationToken)
    {
        _starts++;
        WriteCounts();
        while (!cancellationToken.IsCancellationRequested)
        {
            await ZnTask.NextFrame();
            _iterations++;
            WriteCounts();
        }
    }

    private void WriteCounts()
    {
        if (Entity.GetLocalTransform(out _, out Quaternion rotation, out Vector3 scale))
        {
            Entity.SetLocalTransform(new Vector3(_starts, _iterations, 0.0f), rotation, scale);
        }
    }
}
