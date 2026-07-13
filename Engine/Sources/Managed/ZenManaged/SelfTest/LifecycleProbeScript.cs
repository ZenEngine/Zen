using System.Numerics;

namespace ZenManaged.SelfTest;

/// <summary>
/// ヘッドレステスト用: ライフサイクル発火回数を transform に焼く。
/// position = (OnUpdate 回数, OnFixedUpdate 回数, OnLateUpdate 回数)
/// scale    = (1 + OnEnable 回数, 1 + OnDisable 回数, 1)
/// </summary>
public sealed class LifecycleProbeScript : ZScript
{
    private int _updates;
    private int _fixedUpdates;
    private int _lateUpdates;
    private int _enables;
    private int _disables;

    public override void OnEnable() { _enables++; WriteCounts(); }
    public override void OnDisable() { _disables++; WriteCounts(); }
    public override void OnUpdate(float deltaSeconds) { _updates++; WriteCounts(); }
    public override void OnFixedUpdate(float fixedDeltaSeconds) { _fixedUpdates++; WriteCounts(); }
    public override void OnLateUpdate(float deltaSeconds) { _lateUpdates++; WriteCounts(); }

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
