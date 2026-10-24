using Xunit;
using ZenManaged;

namespace Zen.StateMachine.Tests;

// ===== 処理点(§5.1)=====

public sealed class PIdle : Logged
{
    public override void Update(StateContext<Owner> s, float deltaSeconds)
    {
        s.Owner.Log.Add("update PIdle");
        if (s.Owner.CounterForEventless == 1)
        {
            s.Request<PMove>();
        }
    }
}

public sealed class PMove : Logged
{
    public override void Update(StateContext<Owner> s, float deltaSeconds) => s.Owner.Log.Add("update PMove");
}

public sealed class ProcessPointMachine : StateMachineDefinition<Owner>
{
    protected override void Build(StateMachineBuilder<Owner> b)
    {
        b.State<PIdle>();
        b.State<PMove>();
    }
}

public sealed class PA : Logged;
public sealed class PB : Logged
{
    public override void Enter(StateContext<Owner> s)
    {
        base.Enter(s);
        s.Machine.Send(new Poke(99)); // 処理中に届いた外部イベント = 次の処理点
    }
}
public sealed class PC : Logged;

public sealed class SnapshotMachine : StateMachineDefinition<Owner>
{
    protected override void Build(StateMachineBuilder<Owner> b)
    {
        b.State<PA>();
        b.State<PB>();
        b.State<PC>();
        b.From<PA>().On<Poke>().To<PB>();
        b.From<PB>().On<Poke>().To<PC>();
    }
}

public sealed class QStart : Logged;
public sealed class QRequester : Logged
{
    public override void Enter(StateContext<Owner> s)
    {
        base.Enter(s);
        s.Request<QTarget>();
    }
}
public sealed class QTarget : Logged;
public sealed class QAfter : Logged;
public sealed class QEventless : Logged;

public sealed class OrderingMachine : StateMachineDefinition<Owner>
{
    protected override void Build(StateMachineBuilder<Owner> b)
    {
        b.State<QStart>();
        b.State<QRequester>();
        b.State<QTarget>();
        b.State<QAfter>();
        b.State<QEventless>();
        b.From<QStart>().On<Poke>().To<QRequester>();
        b.From<QRequester>().When(static _ => true, "always").To<QEventless>(); // 内部イベント(Request)が先
        b.From<QTarget>().On<Poke>().To<QAfter>();
    }
}

public sealed class ProcessPointTests : MachineTestBase
{
    [Fact]
    public void UpdateRequest_CommitsInSamePoint_AndEnteredStateIsNotUpdatedUntilNextPoint()
    {
        var owner = new Owner();
        var machine = new StateMachine<Owner>(owner, new ProcessPointMachine());
        Frame(machine);
        Assert.Equal(["enter PIdle", "update PIdle"], owner.Log);
        owner.Log.Clear();
        owner.CounterForEventless = 1;
        Frame(machine);
        Assert.Equal(["update PIdle", "exit PIdle", "enter PMove"], owner.Log); // PMove の Update はこの処理点では呼ばない
        owner.Log.Clear();
        Frame(machine);
        Assert.Equal(["update PMove"], owner.Log);
    }

    [Fact]
    public void ExternalEventSentDuringProcessing_IsHandledAtNextPoint()
    {
        var owner = new Owner();
        var machine = new StateMachine<Owner>(owner, new SnapshotMachine());
        Frame(machine);
        machine.Send(new Poke(1));
        Frame(machine);
        Assert.Equal(["PB"], PathNames(machine)); // PB.Enter が送った Poke はまだ
        Frame(machine);
        Assert.Equal(["PC"], PathNames(machine));
    }

    [Fact]
    public void InternalEvents_BeforeExternal_AndBeforeEventless()
    {
        var owner = new Owner();
        var machine = new StateMachine<Owner>(owner, new OrderingMachine());
        Frame(machine);
        owner.Log.Clear();
        machine.Send(new Poke(1)); // QStart → QRequester(Enter が Request<QTarget>)
        machine.Send(new Poke(2)); // 内部イベントを先に処理するので、これは QTarget で受ける
        Frame(machine);
        Assert.Equal(["exit QStart", "enter QRequester", "exit QRequester", "enter QTarget", "exit QTarget", "enter QAfter"], owner.Log);
        Assert.Equal(["QAfter"], PathNames(machine)); // QRequester の条件遷移(QEventless)より Request が先
    }

    [Fact]
    public void PhasesAreRecordedInTrace()
    {
        var owner = new Owner();
        var machine = new StateMachine<Owner>(owner, new SnapshotMachine());
        Frame(machine);
        machine.Send(new Poke(1));
        Frame(machine);
        TraceRecord transition = machine.Trace.ToArray().Last(r => r.Kind == TraceKind.TransitionTaken);
        Assert.Equal(2, transition.Phase);
        Assert.Equal(TriggerKind.Event, transition.Trigger);
    }
}

// ===== 古い内部イベント(§5.2)=====

public sealed class SAttack : Logged
{
    public override void Enter(StateContext<Owner> s)
    {
        base.Enter(s);
        if (s.Owner.CounterForEventless == 0)
        {
            s.Request<SHit>();
            s.Complete(); // Request が先に処理されて Attack を抜けるので、この完了は古い
        }
    }
}
public sealed class SHit : Logged;
public sealed class SIdle : Logged;

public sealed class StaleMachine : StateMachineDefinition<Owner>
{
    protected override void Build(StateMachineBuilder<Owner> b)
    {
        b.State<SAttack>();
        b.State<SHit>();
        b.State<SIdle>();
        b.From<SAttack>().OnCompleted().To<SIdle>();
    }
}

public sealed class StaleEventTests : MachineTestBase
{
    [Fact]
    public void CompletionOfExitedEntry_IsDropped()
    {
        var owner = new Owner();
        var machine = new StateMachine<Owner>(owner, new StaleMachine());
        Frame(machine);
        Assert.Equal(["SHit"], PathNames(machine));
        Assert.Contains(machine.Trace.ToArray(), r => r.Kind == TraceKind.EventDropped && r.Detail == TraceDetail.Stale);
    }
}

// ===== 選択と階層(§5.8)=====

public sealed class SelIdle : Logged;
public sealed class SelCombat : Logged;
public sealed class SelBlocking : Logged;
public sealed class SelBlock : Logged;
public sealed class SelParry : Logged;
public sealed class SelHit : Logged;
public sealed class SelDead : Logged;
public sealed class SelSponge : Logged
{
    public override bool OnEvent(StateContext<Owner> s, in StateEvent e)
    {
        if (e.TryGet(out Poke poke))
        {
            s.Owner.Log.Add("sponge " + poke.Value);
            return true;
        }
        return false;
    }
}

public sealed class SelectionMachine : StateMachineDefinition<Owner>
{
    protected override void Build(StateMachineBuilder<Owner> b)
    {
        b.State<SelIdle>();
        b.Machine<SelCombat>(m =>
        {
            m.Initial<SelBlocking>();
            m.State<SelBlocking>();
            m.State<SelBlock>();
        });
        b.State<SelParry>();
        b.State<SelHit>();
        b.State<SelDead>();
        b.State<SelSponge>();

        b.From<SelIdle>().On<MoveInput>().To<SelCombat>();
        b.From<SelIdle>().On<Poke>().To<SelSponge>();
        b.From<SelBlocking>().On<Damaged>().When(static o => o.CanParry, "CanParry").To<SelParry>();
        b.From<SelCombat>().On<Damaged>().To<SelBlock>();
        b.From<Root>().On<Damaged>().To<SelHit>();
        b.From<Root>().On<Death>().To<SelDead>();
        b.From<SelDead>().On<Death>().Ignore();
        b.From<Root>().On<Poke>().To<SelHit>();
    }
}

public sealed class SelectionTests : MachineTestBase
{
    private (Owner, StateMachine<Owner>) Start()
    {
        var owner = new Owner();
        var machine = new StateMachine<Owner>(owner, new SelectionMachine());
        Frame(machine);
        return (owner, machine);
    }

    [Fact]
    public void DeepestStateWins_WhenGuardHolds()
    {
        (Owner owner, StateMachine<Owner> machine) = Start();
        machine.Send(new MoveInput());
        Frame(machine);
        owner.CanParry = true;
        machine.Send(new Damaged(5));
        Frame(machine);
        Assert.Equal(["SelParry"], PathNames(machine));
    }

    [Fact]
    public void AllGuardsFalse_FallsBackToParent()
    {
        (Owner owner, StateMachine<Owner> machine) = Start();
        machine.Send(new MoveInput());
        Frame(machine);
        owner.CanParry = false;
        machine.Send(new Damaged(5));
        Frame(machine);
        Assert.Equal(["SelCombat", "SelBlock"], PathNames(machine));
    }

    [Fact]
    public void RootTransition_ActsAsAnyState()
    {
        (_, StateMachine<Owner> machine) = Start();
        machine.Send(new Damaged(1));
        Frame(machine);
        Assert.Equal(["SelHit"], PathNames(machine));
    }

    [Fact]
    public void Ignore_StopsBubblingToRoot()
    {
        (Owner owner, StateMachine<Owner> machine) = Start();
        machine.Send(new Death());
        Frame(machine);
        owner.Log.Clear();
        machine.Send(new Death());
        Frame(machine);
        Assert.Empty(owner.Log); // Dead を退出・再入しない
        Assert.Contains(machine.Trace.ToArray(), r => r.Kind == TraceKind.EventConsumed && r.Detail == TraceDetail.Ignore);
    }

    [Fact]
    public void OnEvent_ConsumesBeforeParent()
    {
        (Owner owner, StateMachine<Owner> machine) = Start();
        machine.Send(new Poke(1));
        Frame(machine);
        Assert.Equal(["SelSponge"], PathNames(machine));
        machine.Send(new Poke(7));
        Frame(machine);
        Assert.Equal(["SelSponge"], PathNames(machine)); // 根の Poke → SelHit へは行かない
        Assert.Contains("sponge 7", owner.Log);
    }

    [Fact]
    public void UnhandledEvent_IsTraced()
    {
        (_, StateMachine<Owner> machine) = Start();
        machine.Send(new MoveInput());
        Frame(machine);
        machine.Send(new MoveInput()); // SelBlocking / SelCombat / Root に MoveInput の遷移は無い
        Frame(machine);
        Assert.Contains(machine.Trace.ToArray(), r => r.Kind == TraceKind.EventUnhandled);
    }
}

// ===== 遷移の確定(§5.9)=====

public sealed class CA : Logged;
public sealed class CA1 : Logged;
public sealed class CA1a : Logged;
public sealed class CA1b : Logged;
public sealed class CA2 : Logged;
public sealed class CB : Logged;

public sealed class CommitMachine : StateMachineDefinition<Owner>
{
    protected override void Build(StateMachineBuilder<Owner> b)
    {
        b.Machine<CA>(a =>
        {
            a.Machine<CA1>(a1 =>
            {
                a1.State<CA1a>();
                a1.State<CA1b>();
            });
            a.State<CA2>();
        });
        b.State<CB>();
        b.From<CA1a>().On<Poke>().To<CA1a>();       // 自己遷移
        b.From<CA>().On<MoveInput>().To<CA1b>();    // 子孫へ(遷移元 CA は留まる)
        b.From<CA1a>().On<Damaged>().To<CA>();      // 祖先へ(CA を退出して入り直す)
        b.From<CA1a>().On<Death>().To<CA2>();       // それ以外(共通祖先 CA は留まる)
    }
}

public sealed class CommitTests : MachineTestBase
{
    private (Owner, StateMachine<Owner>) Start()
    {
        var owner = new Owner();
        var machine = new StateMachine<Owner>(owner, new CommitMachine());
        Frame(machine);
        Assert.Equal(["enter CA", "enter CA1", "enter CA1a"], owner.Log);
        owner.Log.Clear();
        return (owner, machine);
    }

    [Fact]
    public void SelfTransition_ExitsAndReenters_WithNewSerial()
    {
        (Owner owner, StateMachine<Owner> machine) = Start();
        StateId before = machine.CurrentState;
        ulong serialBefore = machine.Trace.ToArray().Last(r => r.Kind == TraceKind.StateEnter).Serial;
        machine.Send(new Poke(0));
        Frame(machine);
        Assert.Equal(["exit CA1a", "enter CA1a"], owner.Log);
        Assert.Equal(before, machine.CurrentState);
        Assert.True(machine.Trace.ToArray().Last(r => r.Kind == TraceKind.StateEnter).Serial > serialBefore);
    }

    [Fact]
    public void ToDescendant_SourceStays()
    {
        (Owner owner, StateMachine<Owner> machine) = Start();
        machine.Send(new MoveInput());
        Frame(machine);
        Assert.Equal(["exit CA1a", "exit CA1", "enter CA1", "enter CA1b"], owner.Log);
    }

    [Fact]
    public void ToAncestor_TargetExitsAndReenters()
    {
        (Owner owner, StateMachine<Owner> machine) = Start();
        machine.Send(new Damaged(0));
        Frame(machine);
        Assert.Equal(["exit CA1a", "exit CA1", "exit CA", "enter CA", "enter CA1", "enter CA1a"], owner.Log);
    }

    [Fact]
    public void ToOther_CommonAncestorStays()
    {
        (Owner owner, StateMachine<Owner> machine) = Start();
        machine.Send(new Death());
        Frame(machine);
        Assert.Equal(["exit CA1a", "exit CA1", "enter CA2"], owner.Log);
        Assert.Equal(["CA", "CA2"], PathNames(machine));
    }
}

// ===== 時間(§5.6.1)=====

public sealed class TWait : Logged;
public sealed class TDone : Logged;
public sealed class TParent : Logged;
public sealed class TChild1 : Logged;
public sealed class TChild2 : Logged;

public sealed class AfterMachine : StateMachineDefinition<Owner>
{
    protected override void Build(StateMachineBuilder<Owner> b)
    {
        b.State<TWait>();
        b.State<TDone>();
        b.From<TWait>().After(0.4f).To<TDone>();
        b.From<TWait>().On<Poke>().To<TWait>();
    }
}

public sealed class AncestorAfterMachine : StateMachineDefinition<Owner>
{
    protected override void Build(StateMachineBuilder<Owner> b)
    {
        b.Machine<TParent>(p =>
        {
            p.State<TChild1>();
            p.State<TChild2>();
        });
        b.State<TDone>();
        b.From<TParent>().After(0.5f).To<TDone>();
        b.From<TChild1>().On<Poke>().To<TChild2>();
    }
}

public sealed class TimeTests : MachineTestBase
{
    private static int FramesUntil(StateMachine<Owner> machine, string stateName, int limit = 200)
    {
        for (int frame = 1; frame <= limit; frame++)
        {
            Frame(machine);
            if (machine.Definition.NameOf(machine.CurrentState) == stateName)
            {
                return frame;
            }
        }
        return -1;
    }

    [Fact]
    public void After_FiresAtExactTick_AndElapsedIsZeroInEnteringPoint()
    {
        var machine = new StateMachine<Owner>(new Owner(), new AfterMachine());
        Frame(machine); // 入場(この処理点での滞在は 0)
        Assert.Equal(24, FramesUntil(machine, "TDone")); // 1/60 × 24 = 0.4(許容差で 1 tick 遅れない)
    }

    [Fact]
    public void After_DoesNotAdvanceWhileClockIsStopped()
    {
        var machine = new StateMachine<Owner>(new Owner(), new AfterMachine());
        Frame(machine);
        for (int i = 0; i < 100; i++)
        {
            machine.Process(0.0f); // 時計を進めない処理点(Pause・凍結)
        }
        Assert.Equal("TWait", machine.Definition.NameOf(machine.CurrentState));
        Assert.Equal(24, FramesUntil(machine, "TDone"));
    }

    [Fact]
    public void After_ResetsOnReentry()
    {
        var machine = new StateMachine<Owner>(new Owner(), new AfterMachine());
        Frame(machine);
        for (int i = 0; i < 20; i++)
        {
            Frame(machine);
        }
        machine.Send(new Poke(0)); // 自己遷移で入り直す
        Assert.Equal(25, FramesUntil(machine, "TDone")); // 入り直した処理点(1)+ 24
    }

    [Fact]
    public void AncestorAfter_IsNotResetByChildTransitions()
    {
        var machine = new StateMachine<Owner>(new Owner(), new AncestorAfterMachine());
        Frame(machine);
        for (int i = 0; i < 15; i++)
        {
            Frame(machine);
        }
        machine.Send(new Poke(0)); // 子の間の遷移
        int frames = FramesUntil(machine, "TDone");
        Assert.Equal(30 - 15, frames); // 親に入ってから 0.5 秒 = 30 tick
    }
}
