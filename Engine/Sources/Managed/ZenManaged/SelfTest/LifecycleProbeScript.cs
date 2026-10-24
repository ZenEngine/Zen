using System.Numerics;

namespace ZenManaged.SelfTest;

/// <summary>
/// ヘッドレステスト用: ライフサイクル発火回数を transform に焼く。
/// position = (Update 回数, FixedStep 回数, PreRender 回数)
/// scale    = (1 + OnEnable 回数, 1 + OnDisable 回数, 1)
/// [Update] は private+partial(生成サンク経路)を意図的に使う=generator のサンク生成のテストを兼ねる。
/// </summary>
[Component]
public sealed partial class LifecycleProbeScript : Component
{
    private int _updates;
    private int _fixedUpdates;
    private int _lateUpdates;
    private int _enables;
    private int _disables;

    public override void OnEnable() { _enables++; WriteCounts(); }
    public override void OnDisable() { _disables++; WriteCounts(); }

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
                new Vector3(1.0f + _enables, 1.0f + _disables, 1.0f));
        }
    }
}
