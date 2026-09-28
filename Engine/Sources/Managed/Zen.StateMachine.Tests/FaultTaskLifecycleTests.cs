using System.Runtime.CompilerServices;
using Xunit;
using ZenManaged;
using ZenManaged.Testing;

namespace Zen.StateMachine.Tests;

// ===== 異常(§5.11)=====

public sealed class FIdle : Logged;
public sealed class FBroken : Logged
{
    public override void Enter(StateContext<Owner> s)
    {
        base.Enter(s);
        throw new InvalidOperationException("enter failed");
    }
}
public sealed class FBrokenChild : Logged;
public sealed class FParent : Logged;
public sealed class FChild : Logged
{
    public override void Exit(StateContext<Owner> s)
    {
        base.Exit(s);
        throw new InvalidOperationException("exit failed");
    }
}
public sealed class FPing : Logged;
public sealed class FPong : Logged;

public sealed class FaultMachine : StateMachineDefinition<Owner>
{
    protected override void Build(StateMachineBuilder<Owner> b)
    {
        b.State<FIdle>();
        b.Machine<FBroken>(m => m.State<FBrokenChild>());
        b.Machine<FParent>(m => m.State<FChild>());
        b.State<FPing>();
        b.State<FPong>();
        b.From<FIdle>().On<Poke>().To<FBroken>();
        b.From<FIdle>().On<MoveInput>().To<FParent>();
        b.From<FParent>().On<Poke>().To<FIdle>();
        b.From<FIdle>().On<Death>().To<FPing>();
        b.From<FPing>().When(static _ => true, "always").To<FPong>();
        b.From<FPong>().When(static _ => true, "always").To<FPing>();
        b.From<FIdle>().On<Damaged>().When(static o => o.Health / (o.Health - o.Health) > 0, "divide").To<FPing>();
    }
}

public sealed class FaultTests : MachineTestBase
{
    private (Owner, StateMachine<Owner>) Start(int capacity = 64)
    {
        var owner = new Owner();
        var machine = new StateMachine<Owner>(owner, new FaultMachine(), new StateMachineOptions { QueueCapacity = capacity });
        Frame(machine);
        owner.Log.Clear();
        return (owner, machine);
    }

    [Fact]
    public void EnterException_AbortsRemainingEnters_AndReports()
    {
        (Owner owner, StateMachine<Owner> machine) = Start();
        long faultsBefore = SimulationFaults.Count;
        machine.Send(new Poke(0));
        Frame(machine);
        Assert.Equal(StateMachineStatus.Faulted, machine.Status);
        Assert.Equal(FaultReason.Exception, machine.Fault!.Reason);
        Assert.Equal(["exit FIdle", "enter FBroken"], owner.Log); // FBrokenChild には入らない
        Assert.Equal(["FBroken"], PathNames(machine)); // 構成は異常時のまま(診断用)
        Assert.Equal(faultsBefore + 1, SimulationFaults.Count);
        Assert.False(machine.Send(new Poke(1)));
    }

    [Fact]
    public void ExitException_ContinuesRemainingExits_ThenFaults()
    {
        (Owner owner, StateMachine<Owner> machine) = Start();
        machine.Send(new MoveInput());
        Frame(machine);
        owner.Log.Clear();
        machine.Send(new Poke(0));
        Frame(machine);
        Assert.Equal(["exit FChild", "exit FParent"], owner.Log); // 残りの Exit は続け、遷移先には入らない
        Assert.Equal(StateMachineStatus.Faulted, machine.Status);
    }

    [Fact]
    public void Livelock_FaultsWithMicrostepLimit_AndKeepsLastTransitions()
    {
        (_, StateMachine<Owner> machine) = Start();
        machine.Send(new Death());
        Frame(machine);
        Assert.Equal(FaultReason.MicrostepLimit, machine.Fault!.Reason);
        Assert.Contains("FPing → FPong (Eventless)", machine.Fault.LastTransitions);
        Assert.Contains("FPong → FPing (Eventless)", machine.Fault.LastTransitions);
    }

    [Fact]
    public void QueueOverflow_FaultsInsteadOfDropping()
    {
        (_, StateMachine<Owner> machine) = Start(capacity: 4);
        for (int i = 0; i < 4; i++)
        {
            Assert.True(machine.Send(new MoveInput()));
        }
        Assert.False(machine.Send(new MoveInput()));
        Assert.Equal(FaultReason.QueueOverflow, machine.Fault!.Reason);
    }

    [Fact]
    public void GuardException_Faults()
    {
        (_, StateMachine<Owner> machine) = Start();
        machine.Send(new Damaged(1));
        Frame(machine);
        Assert.Equal(FaultReason.Exception, machine.Fault!.Reason);
        Assert.IsType<DivideByZeroException>(machine.Fault.Exception);
    }

    [Fact]
    public void Restart_KeepsSerialsGoing_EntersAtNextPoint_AndDoesNotRetractReport()
    {
        (Owner owner, StateMachine<Owner> machine) = Start();
        machine.Send(new Poke(0));
        Frame(machine);
        long faults = SimulationFaults.Count;
        ulong lastSerial = machine.Trace.ToArray().Last(r => r.Kind == TraceKind.StateEnter).Serial;
        machine.Send(new Poke(1)); // Faulted では拒否
        machine.Restart();
        Assert.Equal(StateMachineStatus.Starting, machine.Status);
        Assert.NotNull(machine.LastFault);
        Assert.Null(machine.Fault);
        Assert.Empty(machine.ActivePath); // その場では入らない
        Frame(machine);
        Assert.Equal(StateMachineStatus.Running, machine.Status);
        Assert.Equal(["FIdle"], PathNames(machine));
        Assert.True(machine.Trace.ToArray().Last(r => r.Kind == TraceKind.StateEnter).Serial > lastSerial);
        Assert.Equal(faults, SimulationFaults.Count);
    }

    [Fact]
    public void RestartWhileRunning_Throws()
    {
        (_, StateMachine<Owner> machine) = Start();
        Assert.Throws<InvalidOperationException>(machine.Restart);
    }
}

// ===== タスク(§4.4・§4.6)=====

public sealed class KIdle : Logged;
public sealed class KDone : Logged;
public sealed class KOther : Logged;
public sealed class KWork : Logged
{
    public override void Enter(StateContext<Owner> s)
    {
        base.Enter(s);
        s.RunTask(static async s =>
        {
            try
            {
                for (int i = 0; i < 3; i++)
                {
                    await ZnTask.NextFrame();
                }
                s.Owner.Log.Add("task done");
            }
            finally
            {
                s.Owner.Log.Add("task finally");
                if (s.Owner.CanParry)
                {
                    s.Request<KOther>();              // 退出中の段からの要求は捨てる
                    s.Machine.Send(new Poke(42));     // Send は状態の寿命に属さない = 次の状態で受ける
                }
            }
        });
    }
}
public sealed class KFaulty : Logged
{
    public override void Enter(StateContext<Owner> s)
    {
        base.Enter(s);
        s.RunTask(static async _ =>
        {
            await ZnTask.NextFrame();
            throw new InvalidOperationException("task failed");
        });
    }
}
public sealed class KStubborn : Logged
{
    public override void Enter(StateContext<Owner> s)
    {
        base.Enter(s);
        s.RunTask(static async s =>
        {
            try
            {
                await ZnTask.NextFrame();
                await ZnTask.NextFrame();
            }
            catch (OperationCanceledException)
            {
                s.Owner.Log.Add("swallowed");
            }
            await new ForeignAwaitable(); // キャンセルを握りつぶして生き延びる(アナライザが禁じる形)
        });
    }
}
public sealed class KTwice : Logged
{
    public override void Enter(StateContext<Owner> s)
    {
        base.Enter(s);
        s.RunTask(static _ => ZnTask.Completed);
        s.RunTask(static _ => ZnTask.Completed);
    }
}

public sealed class ForeignAwaitable : INotifyCompletion
{
    public ForeignAwaitable GetAwaiter() => this;

    public bool IsCompleted => false;

    public void OnCompleted(Action continuation) { }

    public void GetResult() { }
}

public sealed class TaskMachine : StateMachineDefinition<Owner>
{
    protected override void Build(StateMachineBuilder<Owner> b)
    {
        b.State<KIdle>();
        b.State<KWork>();
        b.State<KDone>().IgnoreCompletion();
        b.State<KOther>();
        b.State<KFaulty>();
        b.State<KStubborn>();
        b.State<KTwice>();
        b.From<KIdle>().On<MoveInput>().To<KWork>();
        b.From<KIdle>().On<Death>().To<KFaulty>();
        b.From<KIdle>().On<Damaged>().To<KStubborn>();
        b.From<KIdle>().On<Poke>().When(static o => o.Health == 1, "twice").To<KTwice>();
        b.From<KWork>().OnCompleted().To<KDone>();
        b.From<KWork>().On<Damaged>().To<KIdle>();
        b.From<KStubborn>().On<Poke>().To<KIdle>();
        b.From<KIdle>().On<Poke>().To<KOther>();
    }
}

public sealed class TaskTests : MachineTestBase
{
    private (Owner, StateMachine<Owner>) Start()
    {
        var owner = new Owner();
        var machine = new StateMachine<Owner>(owner, new TaskMachine());
        Frame(machine);
        owner.Log.Clear();
        return (owner, machine);
    }

    [Fact]
    public void TaskCompletion_TransitionsViaStateCompleted()
    {
        (Owner owner, StateMachine<Owner> machine) = Start();
        machine.Send(new MoveInput());
        Frame(machine);
        for (int i = 0; i < 3; i++)
        {
            Frame(machine);
        }
        Assert.Equal(["KDone"], PathNames(machine));
        Assert.Equal(["exit KIdle", "enter KWork", "task done", "task finally", "exit KWork", "enter KDone"], owner.Log);
        Assert.Contains(machine.Trace.ToArray(), r => r.Kind == TraceKind.TransitionTaken && r.Trigger == TriggerKind.Completion);
    }

    [Fact]
    public void Exit_CancelsTaskFirst_FinallyBeforeExit_RequestIgnored_SendDelivered()
    {
        (Owner owner, StateMachine<Owner> machine) = Start();
        owner.CanParry = true;
        machine.Send(new MoveInput());
        Frame(machine);
        owner.Log.Clear();
        machine.Send(new Damaged(1)); // 途中で抜ける
        Frame(machine);
        Assert.Equal(["task finally", "exit KWork", "enter KIdle"], owner.Log);
        Assert.Contains(machine.Trace.ToArray(), r => r.Kind == TraceKind.EventDropped && r.Trigger == TriggerKind.Request);
        Assert.Contains(machine.Trace.ToArray(), r => r.Kind == TraceKind.TaskCanceled);
        Frame(machine); // 後始末から送った Poke は次の状態(KIdle)が受ける
        Assert.Equal(["KOther"], PathNames(machine));
    }

    [Fact]
    public void TaskException_Faults()
    {
        (_, StateMachine<Owner> machine) = Start();
        machine.Send(new Death());
        Frame(machine);
        Frame(machine);
        Assert.Equal(StateMachineStatus.Faulted, machine.Status);
        Assert.Equal("task failed", machine.Fault!.Exception!.Message);
    }

    [Fact]
    public void SwallowedCancellation_FaultsWithCancellationIgnored_AfterExits()
    {
        (Owner owner, StateMachine<Owner> machine) = Start();
        machine.Send(new Damaged(1));
        Frame(machine);
        owner.Log.Clear();
        machine.Send(new Poke(0));
        Frame(machine);
        Assert.Equal(["swallowed", "exit KStubborn"], owner.Log); // Exit は呼び終えてから Faulted
        Assert.Equal(FaultReason.CancellationIgnored, machine.Fault!.Reason);
    }

    [Fact]
    public void SecondRunTaskInSameStage_Faults()
    {
        (Owner owner, StateMachine<Owner> machine) = Start();
        owner.Health = 1;
        machine.Send(new Poke(0));
        Frame(machine);
        Assert.Equal(FaultReason.Exception, machine.Fault!.Reason);
    }

    [Fact]
    public void Fault_AbortsTasksWithoutRunningFinally()
    {
        (Owner owner, StateMachine<Owner> machine) = Start();
        machine.Send(new MoveInput());
        Frame(machine);
        owner.Log.Clear();
        for (int i = 0; i < 70; i++)
        {
            machine.Send(new Poke(i)); // 容量超過で Faulted
        }
        Assert.Equal(FaultReason.QueueOverflow, machine.Fault!.Reason);
        for (int i = 0; i < 5; i++)
        {
            Frame(machine);
        }
        Assert.DoesNotContain("task finally", owner.Log); // 打ち切りでは後始末も走らない
        Assert.DoesNotContain("task done", owner.Log);
    }
}

// ===== ライフサイクル(§6)=====

public sealed class LOuter : Logged;
public sealed class LInner : Logged
{
    public override void Enter(StateContext<Owner> s)
    {
        base.Enter(s);
        s.Owner.CounterForEventless++;
    }
}
public sealed class LNext : Logged;

public sealed class LifecycleMachine : StateMachineDefinition<Owner>
{
    protected override void Build(StateMachineBuilder<Owner> b)
    {
        b.Machine<LOuter>(m => m.State<LInner>());
        b.State<LNext>();
        b.From<LInner>().On<Poke>().To<LNext>();
    }
}

public sealed class LifecycleTests : MachineTestBase
{
    [Fact]
    public void Stop_ExitsLeafToRoot_AndRejectsSend()
    {
        var owner = new Owner();
        var machine = new StateMachine<Owner>(owner, new LifecycleMachine());
        Frame(machine);
        owner.Log.Clear();
        machine.Stop();
        Assert.Equal(["exit LInner", "exit LOuter"], owner.Log);
        Assert.Equal(StateMachineStatus.Stopped, machine.Status);
        Assert.False(machine.Send(new Poke(0)));
        Assert.Contains(machine.Trace.ToArray(), r => r.Kind == TraceKind.EventRejected && r.Detail == TraceDetail.Stopped);
    }

    [Fact]
    public void StartingAcceptsSend_ReadAfterInitialEntry()
    {
        var owner = new Owner();
        var machine = new StateMachine<Owner>(owner, new LifecycleMachine());
        Assert.Equal(StateMachineStatus.Starting, machine.Status);
        Assert.True(machine.Send(new Poke(0)));
        Frame(machine);
        Assert.Equal(["enter LOuter", "enter LInner", "exit LInner", "exit LOuter", "enter LNext"], owner.Log);
    }

    [Fact]
    public void StopWhileStarting_CallsNoExit()
    {
        var owner = new Owner();
        var machine = new StateMachine<Owner>(owner, new LifecycleMachine());
        machine.Stop();
        Assert.Empty(owner.Log);
        Assert.Equal(StateMachineStatus.Stopped, machine.Status);
        machine.Start();
        Frame(machine);
        Assert.Equal(["LOuter", "LInner"], PathNames(machine));
    }

    [Fact]
    public void ProcessIsNotReentrant_AndStopInsideProcessThrows()
    {
        var owner = new Owner();
        var machine = new StateMachine<Owner>(owner, new ReentryMachine());
        Frame(machine);
        Assert.Equal(StateMachineStatus.Faulted, machine.Status); // Enter の中の Stop は例外 = Faulted
        Assert.IsType<InvalidOperationException>(machine.Fault!.Exception);
    }

    [Fact]
    public void OtherThread_Throws()
    {
        var machine = new StateMachine<Owner>(new Owner(), new LifecycleMachine());
        Exception? caught = null;
        var thread = new Thread(() =>
        {
            try { machine.Send(new Poke(0)); }
            catch (Exception e) { caught = e; }
        });
        thread.Start();
        thread.Join();
        Assert.IsType<InvalidOperationException>(caught);
    }
}

public sealed class RStopper : State<Owner>
{
    public override void Enter(StateContext<Owner> s) => s.Machine.Stop();
}

public sealed class ReentryMachine : StateMachineDefinition<Owner>
{
    protected override void Build(StateMachineBuilder<Owner> b) => b.State<RStopper>();
}
