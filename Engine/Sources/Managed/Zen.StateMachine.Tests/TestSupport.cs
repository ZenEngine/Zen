using Xunit;
using ZenManaged;
using ZenManaged.Testing;

[assembly: CollectionBehavior(DisableTestParallelization = true)]

namespace Zen.StateMachine.Tests;

/// <summary>テストの所有者。状態はフィールドを持てないので、記録と条件は所有者に置く。</summary>
public sealed class Owner
{
    public readonly List<string> Log = new();
    public bool CanParry;
    public float VelocityY;
    public int Health = 100;
    public bool GateOpen;
    public int CounterForEventless;
}

public readonly record struct Damaged(int Amount);
public readonly record struct Death;
public readonly record struct Poke(int Value);
public readonly record struct MoveInput;

/// <summary>Enter / Exit を記録する状態の基底。</summary>
public abstract class Logged : State<Owner>
{
    public override void Enter(StateContext<Owner> s) => s.Owner.Log.Add("enter " + GetType().Name);

    public override void Exit(StateContext<Owner> s) => s.Owner.Log.Add("exit " + GetType().Name);
}

/// <summary>ホスト無しでフレームを進める(ZnTask のポンプ → 処理点)。</summary>
public abstract class MachineTestBase : IDisposable
{
    protected const float Dt = 1.0f / 60.0f;

    protected MachineTestBase() => ZnTaskTestHost.Reset();

    public void Dispose() => ZnTaskTestHost.Reset();

    protected static void Frame<T>(StateMachine<T> machine, float dt = Dt) where T : class
    {
        ZnTaskTestHost.Frame(dt);
        machine.Process(dt);
    }

    protected static string Name<T>(StateMachine<T> machine, StateId id) where T : class => machine.Definition.NameOf(id);

    protected static string[] PathNames<T>(StateMachine<T> machine) where T : class
        => machine.ActivePath.Select(id => machine.Definition.NameOf(id)).ToArray();
}
