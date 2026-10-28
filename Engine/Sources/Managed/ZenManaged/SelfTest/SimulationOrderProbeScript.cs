using System.Numerics;

namespace ZenManaged.SelfTest;

/// <summary>
/// ヘッドレステスト用: シミュレーションの順序の保証を transform に焼く(GameplayScriptingModel.md §6 のライフサイクル)。
/// 相手は名前 "order-a" / "order-b" の Entity に付いた同じ probe。
/// position = (OnSimulate を始めた時点で OnBeginSimulation を終えていた相手の数(自分を含む),
///             OnEndSimulation の時点で OnSimulate の finally が走り終えていたら 1,
///             OnEndSimulation の回数)
/// scale    = (1 + OnBeginSimulation の回数, 1, 1)
/// </summary>
[Component]
public sealed class SimulationOrderProbeScript : Component
{
    private int _begins;
    private int _ends;
    private int _begunAtSimulate;
    private int _cancelledBeforeEnd;
    private bool _simulateFinished;

    public bool BeganSimulation { get; private set; }

    public override void OnBeginSimulation()
    {
        BeganSimulation = true;
        _simulateFinished = false;
        _begins++;
        WriteCounts();
    }

    public override async ZnTask OnSimulate(CancellationToken cancellationToken)
    {
        _begunAtSimulate = CountBegun("order-a") + CountBegun("order-b");
        WriteCounts();
        try
        {
            while (!cancellationToken.IsCancellationRequested)
            {
                await ZnTask.NextFrame(cancellationToken);
            }
        }
        finally
        {
            _simulateFinished = true;
        }
    }

    public override void OnEndSimulation()
    {
        BeganSimulation = false;
        _ends++;
        _cancelledBeforeEnd = _simulateFinished ? 1 : 0;
        WriteCounts();
    }

    private static int CountBegun(string name)
        => World.Find(name).GetComponent<SimulationOrderProbeScript>() is { BeganSimulation: true } ? 1 : 0;

    private void WriteCounts()
    {
        if (Entity.GetLocalTransform(out _, out Quaternion rotation, out _))
        {
            Entity.SetLocalTransform(
                new Vector3(_begunAtSimulate, _cancelledBeforeEnd, _ends),
                rotation,
                new Vector3(1.0f + _begins, 1.0f, 1.0f));
        }
    }
}
