using System.Numerics;

namespace ZenManaged.SelfTest;

/// <summary>
/// ヘッドレステスト用: ライフサイクル発火回数を transform に焼く。
/// position = (Update 回数, FixedStep 回数, PreRender 回数)
/// scale    = (1 + OnBeginSimulation 回数, 1 + OnEndSimulation 回数, 1)
/// [Update] は private+partial(生成サンク経路)を意図的に使う=generator のサンク生成のテストを兼ねる。
/// </summary>
[Component]
public sealed partial class LifecycleProbeScript : Component
{
    private int _updates;
    private int _fixedUpdates;
    private int _lateUpdates;
    private int _begins;
    private int _ends;

    public override void OnBeginSimulation() { _begins++; WriteCounts(); }
    public override void OnEndSimulation() { _ends++; WriteCounts(); }

    [Update]
    private void Tick(in TickContext context) { _updates++; WriteCounts(); }

    [Update(UpdatePhase.FixedStep)]
    private void FixedTick(in TickContext context) { _fixedUpdates++; WriteCounts(); }

    [Update(UpdatePhase.PreRender)]
    private void PreRenderTick(in TickContext context) { _lateUpdates++; WriteCounts(); }

    private void WriteCounts()
    {
        if (Entity.GetLocalTransform(out _, out Quaternion rotation, out _))
        {
            Entity.SetLocalTransform(
                new Vector3(_updates, _fixedUpdates, _lateUpdates),
                rotation,
                new Vector3(1.0f + _begins, 1.0f + _ends, 1.0f));
        }
    }
}
