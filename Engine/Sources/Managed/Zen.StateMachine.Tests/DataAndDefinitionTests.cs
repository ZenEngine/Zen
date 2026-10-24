using System.Text;
using System.Text.Json;
using Xunit;
using ZenManaged;

namespace Zen.StateMachine.Tests;

// ===== ローカルデータ・きっかけ(§3.2・§5.10)=====

public struct ComboData
{
    public int ComboIndex;
    public int Updates;
}

public sealed class DIdle : Logged;
public sealed class DCombo : State<Owner>
{
    public override void Enter(StateContext<Owner> s)
    {
        ref ComboData data = ref s.Local<ComboData>();
        data.ComboIndex++;
        if (s.Trigger.TryGet(out Damaged damaged))
        {
            s.Owner.Log.Add("damage " + damaged.Amount);
        }
        s.Owner.Log.Add("combo " + data.ComboIndex);
    }

    public override void Update(StateContext<Owner> s, float deltaSeconds)
    {
        ref ComboData data = ref s.Local<ComboData>();
        data.Updates++;
        if (s.Owner.CounterForEventless == 7)
        {
            _ = s.Trigger; // Enter / Exit の外で読むと例外
        }
        if (s.Owner.CounterForEventless == 8)
        {
            _ = s.Local<int>(); // 宣言と違う型
        }
    }

    public override void Exit(StateContext<Owner> s)
        => s.Owner.Log.Add("updates " + s.Local<ComboData>().Updates);
}

public sealed class DataMachine : StateMachineDefinition<Owner>
{
    protected override void Build(StateMachineBuilder<Owner> b)
    {
        b.State<DIdle>();
        b.State<DCombo>().WithLocal<ComboData>();
        b.From<DIdle>().On<Damaged>().To<DCombo>();
        b.From<DCombo>().On<Poke>().To<DIdle>();
    }
}

public sealed class DataTests : MachineTestBase
{
    [Fact]
    public void LocalData_StableDuringStay_ResetOnEntry_TriggerPayloadInEnter()
    {
        var owner = new Owner();
        var machine = new StateMachine<Owner>(owner, new DataMachine());
        Frame(machine);
        owner.Log.Clear();
        machine.Send(new Damaged(12));
        Frame(machine);
        Frame(machine);
        Frame(machine);
        machine.Send(new Poke(0));
        Frame(machine);
        machine.Send(new Damaged(3));
        Frame(machine);
        Assert.Equal(["exit DIdle", "damage 12", "combo 1", "updates 3", "enter DIdle", "exit DIdle", "damage 3", "combo 1"], owner.Log);
    }

    [Fact]
    public void TriggerOutsideEnterExit_Faults()
    {
        var owner = new Owner();
        var machine = new StateMachine<Owner>(owner, new DataMachine());
        Frame(machine);
        machine.Send(new Damaged(1));
        Frame(machine);
        owner.CounterForEventless = 7;
        Frame(machine);
        Assert.Equal(FaultReason.Exception, machine.Fault!.Reason);
    }

    [Fact]
    public void LocalOfWrongType_Faults()
    {
        var owner = new Owner();
        var machine = new StateMachine<Owner>(owner, new DataMachine());
        Frame(machine);
        machine.Send(new Damaged(1));
        Frame(machine);
        owner.CounterForEventless = 8;
        Frame(machine);
        Assert.Equal(FaultReason.Exception, machine.Fault!.Reason);
        Assert.Contains("ComboData", machine.Fault.Exception!.Message);
    }

    [Fact]
    public void SimState_HashIsDeterministic_AndChangesWithState()
    {
        var a = new StateMachine<Owner>(new Owner(), new DataMachine());
        var b = new StateMachine<Owner>(new Owner(), new DataMachine());
        Frame(a);
        b.Process(Dt); // 同じ時刻・同じ入力
        Assert.Equal(a.FormatSimStateForHash(), b.FormatSimStateForHash());
        string before = a.FormatSimStateForHash();
        a.Send(new Damaged(1));
        Assert.NotEqual(before, a.FormatSimStateForHash()); // 保留イベントもハッシュに入る
        Frame(a);
        using var stream = new MemoryStream();
        using (var writer = new Utf8JsonWriter(stream))
        {
            writer.WriteStartObject();
            a.WriteSimStateJson(writer, "machine");
            writer.WriteEndObject();
        }
        string json = Encoding.UTF8.GetString(stream.ToArray());
        Assert.Contains("\"status\":\"Running\"", json);
        Assert.Contains("\"state\":\"DCombo\"", json);
        Assert.Contains("\"ComboIndex\":1", json);
    }
}

// ===== 定義の検証・書き出し(§4.1・§12)=====

public sealed class VA : Logged;
public sealed class VB : Logged;
public sealed class VC : Logged;

public sealed class UnreachableMachine : StateMachineDefinition<Owner>
{
    protected override void Build(StateMachineBuilder<Owner> b)
    {
        b.State<VA>();
        b.State<VB>();
        b.State<VC>();
        b.From<VA>().On<Poke>().To<VB>();
        b.From<VA>().On<Poke>().When(static o => o.CanParry).To<VC>(); // ガード無しの後ろ = 決して選ばれない
    }
}

public sealed class BadAfterMachine : StateMachineDefinition<Owner>
{
    protected override void Build(StateMachineBuilder<Owner> b)
    {
        b.State<VA>();
        b.State<VB>();
        b.From<VA>().After(0.0f).To<VB>();
    }
}

public sealed class BadInitialMachine : StateMachineDefinition<Owner>
{
    protected override void Build(StateMachineBuilder<Owner> b)
    {
        b.Machine<VA>(m => m.State<VB>());
        b.State<VC>();
        b.Initial<VB>(); // 根の直接の子ではない
    }
}

public sealed class UndeclaredTargetMachine : StateMachineDefinition<Owner>
{
    protected override void Build(StateMachineBuilder<Owner> b)
    {
        b.State<VA>();
        b.From<VA>().On<Poke>().To<VB>();
        b.State<VA>();
    }
}

public sealed class DefinitionTests
{
    [Fact]
    public void UnreachableTransition_IsRejected()
    {
        var error = Assert.Throws<StateMachineDefinitionException>(() => new UnreachableMachine().Validate());
        Assert.Contains(error.Errors, e => e.Contains("決して選ばれません"));
    }

    [Fact]
    public void AfterZero_IsRejected()
    {
        var error = Assert.Throws<StateMachineDefinitionException>(() => new BadAfterMachine().Validate());
        Assert.Contains(error.Errors, e => e.Contains("After"));
    }

    [Fact]
    public void InitialMustBeDirectChild()
    {
        var error = Assert.Throws<StateMachineDefinitionException>(() => new BadInitialMachine().Validate());
        Assert.Contains(error.Errors, e => e.Contains("直接の子"));
    }

    [Fact]
    public void UndeclaredTargetAndDuplicateState_AreReportedTogether()
    {
        var error = Assert.Throws<StateMachineDefinitionException>(() => new UndeclaredTargetMachine().Validate());
        Assert.Contains(error.Errors, e => e.Contains("宣言されていません"));
        Assert.Contains(error.Errors, e => e.Contains("2 回宣言"));
    }

    [Fact]
    public void StateId_IsStableCanonicalHash()
    {
        Assert.Equal(StateId.Of(typeof(VA)), StateId.Of<VA>());
        Assert.Equal(StateId.Of<SelIdle>(), new SelectionMachine().IdOf<SelIdle>());
        Assert.NotEqual(StateId.Of<VA>(), StateId.Of<VB>());
        Assert.Equal("Zen.StateMachine.Tests.VA", StateId.CanonicalName(typeof(VA)));
    }

    [Fact]
    public void Mermaid_ContainsTreeAndGuardedTransitions()
    {
        string mermaid = new SelectionMachine().ToMermaid();
        Assert.StartsWith("stateDiagram-v2", mermaid);
        Assert.Contains("state SelCombat {", mermaid);
        Assert.Contains("SelBlocking --> SelParry : Damaged [CanParry]", mermaid);
        Assert.Contains("SelDead --> SelDead : Death (ignore)", mermaid);
        Assert.Contains("any Damaged", mermaid);
    }
}
