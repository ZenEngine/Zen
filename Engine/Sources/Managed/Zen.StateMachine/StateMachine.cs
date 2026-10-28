using System.Diagnostics;
using System.Globalization;
using System.Reflection;
using System.Text;
using System.Text.Json;
using ZenManaged;

namespace Zen.StateMachine;

/// <summary>機械の状態(Docs/Design/StateMachine.md §6.1)。Pause・凍結は Status にしない(処理点が来ないだけ)。</summary>
public enum StateMachineStatus : byte
{
    /// <summary>作られた直後・Start / Restart の直後。次の処理点で初期構成へ入る。Send は受け付ける。</summary>
    Starting,
    Running,
    /// <summary>Stop 済み(構成は空)。</summary>
    Stopped,
    /// <summary>異常(§5.11)。構成・ローカルデータ・キューは異常時のまま残す(診断用)。</summary>
    Faulted,
}

/// <summary>異常の理由(§5.11)。</summary>
public enum FaultReason : byte
{
    Exception,
    MicrostepLimit,
    QueueOverflow,
    CancellationIgnored,
    InvalidRuntimeState,
}

/// <summary>異常の記録。<see cref="LastTransitions"/> は直前の遷移(古い順)。</summary>
public sealed record StateMachineFault(
    FaultReason Reason,
    StateId State,
    string StateName,
    Exception? Exception,
    IReadOnlyList<string> LastTransitions,
    ulong Tick);

/// <summary>機械の設定。</summary>
public sealed class StateMachineOptions
{
    /// <summary>診断用の名前(Trace・異常報告。既定は「所有者の型名.定義名」)。</summary>
    public string? Label { get; init; }

    /// <summary>タスクの寿命の親(既定は作った時点の現在スコープ = 所有者のスクリプトのスコープ)。</summary>
    public TaskScope? ParentScope { get; init; }

    /// <summary>内部・外部キューの容量(既定 各 64)。超えたら Faulted(QueueOverflow)。</summary>
    public int QueueCapacity { get; init; } = 64;

    /// <summary>1 回の安定化のマイクロステップ数の上限(既定 16)。超えたら Faulted(MicrostepLimit)。</summary>
    public int MaxMicrostepsPerStabilize { get; init; } = 16;

    /// <summary>Trace の件数(既定 256)。</summary>
    public int TraceCapacity { get; init; } = 256;
}

/// <summary>
/// 状態機械の個体(Docs/Design/StateMachine.md)。所有者の <c>[Update]</c> から <see cref="Process"/> を 1 回呼ぶ。
/// <para>実行モデル: 各処理点で、保留中の仕事の有界なスナップショットを決定的な順で消費して安定した構成に達し、
/// Update を高々 1 回実行し、もう一度安定した構成に達する(§5)。</para>
/// <para>所有者の <c>OnEndSimulation</c> で <see cref="Stop"/> を呼ぶ(Exit が葉から呼ばれる)。シミュレーションのスレッド専用。</para>
/// </summary>
public sealed class StateMachine<TOwner> : ISimStateValue where TOwner : class
{
    private struct Stage
    {
        public int State;
        public ulong Serial;
        public double EnteredAt;
        public TaskScope Scope;
        public bool Exiting;
        public bool HasTask;
    }

    private enum InternalKind : byte { Request, Completion }

    private readonly record struct InternalEvent(InternalKind Kind, int State, ulong Serial, int Target);

    private abstract class LocalSlot
    {
        public abstract void Reset();

        public abstract object Boxed { get; }
    }

    private sealed class LocalSlot<T> : LocalSlot where T : struct
    {
        public T Value;

        public override void Reset() => Value = default;

        public override object Boxed => Value;
    }

    private const double TimeEpsilon = 1e-6;
    private const int LastTransitionCapacity = 16;

    private readonly CompiledDefinition<TOwner> _def;
    private readonly StateMachineOptions _options;
    private readonly TaskScope _parentScope;
    private readonly int _threadId;
    private readonly Stage[] _stages;
    private readonly LocalSlot?[] _locals;
    private readonly Queue<InternalEvent> _internal = new();
    private readonly Queue<IEventSlot> _external = new();
    private readonly Dictionary<Type, IEventSlot> _eventSlots = new();
    private readonly string[] _lastTransitions = new string[LastTransitionCapacity];
    private int _lastTransitionNext;
    private int _lastTransitionCount;
    private TaskScope _scope;
    private int _stageCount;
    private ulong _serialCounter;
    private double _rootEnteredAt;
    private int _previousState = -1;
    private bool _inProcess;
    private bool _inCommit;
    private byte _phase;
    private int _commitState = -1;
    private ulong _commitSerial;
    private StateTrigger _trigger;
    private (FaultReason Reason, int State, Exception? Exception)? _pendingFault;

    public StateMachine(TOwner owner, StateMachineDefinition<TOwner> definition, StateMachineOptions? options = null)
    {
        Owner = owner ?? throw new ArgumentNullException(nameof(owner));
        Definition = definition ?? throw new ArgumentNullException(nameof(definition));
        _def = definition.Compiled;
        _options = options ?? new StateMachineOptions();
        Label = _options.Label ?? $"{typeof(TOwner).Name}.{definition.Name}";
        _threadId = Environment.CurrentManagedThreadId;
        _parentScope = _options.ParentScope ?? TaskScope.Current;
        _scope = _parentScope.CreateChild(Label);
        _stages = new Stage[Math.Max(1, _def.MaxDepth)];
        _locals = new LocalSlot?[_def.Count];
        for (int i = 0; i < _def.Count; i++)
        {
            if (_def.LocalTypes[i] is { } localType)
            {
                // ローカルデータの記憶域は個体ごとに 1 回だけ確保し、以後動かさない(§3.2)。
                _locals[i] = (LocalSlot)Activator.CreateInstance(typeof(LocalSlot<>).MakeGenericType(typeof(TOwner), localType))!;
            }
        }
        Trace = new StateMachineTrace(_options.TraceCapacity);
    }

    public TOwner Owner { get; }

    public StateMachineDefinition<TOwner> Definition { get; }

    /// <summary>診断用の名前。</summary>
    public string Label { get; }

    public StateMachineStatus Status { get; private set; } = StateMachineStatus.Starting;

    /// <summary>異常(Faulted のときだけ)。</summary>
    public StateMachineFault? Fault { get; private set; }

    /// <summary>直前の異常(Restart の後も残る)。</summary>
    public StateMachineFault? LastFault { get; private set; }

    public StateMachineTrace Trace { get; }

    /// <summary>構成(根の直下から葉まで)。</summary>
    public StateId[] ActivePath
    {
        get
        {
            var path = new StateId[_stageCount];
            for (int i = 0; i < _stageCount; i++)
            {
                path[i] = _def.Ids[_stages[i].State];
            }
            return path;
        }
    }

    /// <summary>葉の状態(構成が空なら RootId)。</summary>
    public StateId CurrentState => _stageCount > 0 ? _def.Ids[_stages[_stageCount - 1].State] : StateId.RootId;

    /// <summary>直前の葉の状態(まだ遷移していなければ RootId)。</summary>
    public StateId PreviousState => _previousState > 0 ? _def.Ids[_previousState] : StateId.RootId;

    /// <summary>構成に <typeparamref name="TState"/> があるか(祖先を含む)。</summary>
    public bool IsInState<TState>() where TState : State<TOwner>
    {
        if (!_def.TryIndexOf(typeof(TState), out int state))
        {
            return false;
        }
        int depth = _def.Depth[state] - 1;
        return depth < _stageCount && _stages[depth].State == state;
    }

    private double Now => _scope.Clock.Now;

    private int LeafState => _stageCount > 0 ? _stages[_stageCount - 1].State : 0;

    // ===== ライフサイクル(§6) =====

    /// <summary>Stopped から始め直す(次の処理点で初期構成へ入る)。</summary>
    public void Start()
    {
        CheckThread();
        if (Status != StateMachineStatus.Stopped)
        {
            throw new InvalidOperationException($"Start は Stopped のときだけ呼べます(今は {Status}。Faulted からは Restart)");
        }
        ResetToStarting();
    }

    /// <summary>
    /// 初期構成からやり直す(Faulted か Stopped のときだけ。§5.11.1)。Exit は呼ばない・キューとローカルデータを捨てる・
    /// 入場番号は進め続ける・異常報告は取り消さない・初期構成へ入るのは次の処理点。
    /// </summary>
    public void Restart()
    {
        CheckThread();
        if (_inProcess || _inCommit)
        {
            throw new InvalidOperationException("状態機械の処理の途中で Restart は呼べません");
        }
        if (Status is StateMachineStatus.Running or StateMachineStatus.Starting)
        {
            throw new InvalidOperationException($"Restart は Faulted か Stopped のときだけ呼べます(今は {Status})");
        }
        if (Status == StateMachineStatus.Faulted)
        {
            LastFault = Fault;
            Fault = null;
        }
        ResetToStarting();
    }

    private void ResetToStarting()
    {
        int dropped = _internal.Count + _external.Count;
        ClearQueues();
        if (dropped > 0)
        {
            Record(TraceKind.EventDropped, detail: TraceDetail.Restart);
        }
        foreach (LocalSlot? slot in _locals)
        {
            slot?.Reset();
        }
        for (int i = 0; i < _stageCount; i++)
        {
            _stages[i] = default;
        }
        _stageCount = 0;
        if (_scope.IsStopping)
        {
            _scope = _parentScope.CreateChild(Label);
        }
        Status = StateMachineStatus.Starting;
        Record(TraceKind.MachineRestarted);
    }

    /// <summary>
    /// 止める(所有者の OnEndSimulation・破棄で呼ぶ)。葉から根の直下まで 1 段ずつ「タスクのキャンセル(後始末を同期で終える)→ Exit」。
    /// Exit の例外は残りの Exit を呼び終えてから Faulted にする。
    /// </summary>
    public void Stop()
    {
        CheckThread();
        if (_inProcess || _inCommit)
        {
            throw new InvalidOperationException("状態機械の処理の途中で Stop は呼べません(処理点の外から呼ぶ)");
        }
        switch (Status)
        {
            case StateMachineStatus.Stopped:
            case StateMachineStatus.Faulted:
                return;
            case StateMachineStatus.Starting:
                ClearQueues();
                Status = StateMachineStatus.Stopped;
                Record(TraceKind.MachineStopped);
                return;
        }
        _inCommit = true;
        _pendingFault = null;
        var trigger = new StateTrigger(TriggerKind.Stop, default, null);
        try
        {
            for (int i = _stageCount - 1; i >= 0 && Status != StateMachineStatus.Faulted; i--)
            {
                ExitStage(i, trigger);
            }
        }
        finally
        {
            _inCommit = false;
        }
        if (Status == StateMachineStatus.Faulted)
        {
            return; // 退出の途中で異常(キューの容量超過など)。以後の Exit は呼ばない
        }
        ClearQueues();
        if (_pendingFault is { } fault)
        {
            _pendingFault = null;
            EnterFault(fault.Reason, fault.State, fault.Exception);
            return;
        }
        Status = StateMachineStatus.Stopped;
        Record(TraceKind.MachineStopped);
    }

    private void ClearQueues()
    {
        _internal.Clear();
        _external.Clear();
        foreach (IEventSlot slot in _eventSlots.Values)
        {
            slot.Clear();
        }
    }

    // ===== イベント =====

    /// <summary>
    /// 外部イベントを送る(外部キューへ積むだけ。処理は処理点で)。Stopped / Faulted では false。
    /// 容量を超えたら機械は Faulted(QueueOverflow)になり false(黙って捨てない)。
    /// </summary>
    public bool Send<TEvent>(in TEvent evt)
    {
        CheckThread();
        uint key = EventTypeKey<TEvent>.Value;
        if (Status is StateMachineStatus.Stopped or StateMachineStatus.Faulted)
        {
            Record(TraceKind.EventRejected, eventKey: key,
                detail: Status == StateMachineStatus.Faulted ? TraceDetail.Faulted : TraceDetail.Stopped);
            return false;
        }
        if (_external.Count >= _options.QueueCapacity)
        {
            EnterFault(FaultReason.QueueOverflow, LeafState, null);
            return false;
        }
        if (!_eventSlots.TryGetValue(typeof(TEvent), out IEventSlot? slot))
        {
            slot = new EventSlot<TEvent>();
            _eventSlots[typeof(TEvent)] = slot;
        }
        ((EventSlot<TEvent>)slot).Push(evt);
        _external.Enqueue(slot);
        Record(TraceKind.EventQueued, eventKey: key);
        return true;
    }

    private static class EventTypeKey<T>
    {
        public static readonly uint Value = StateId.Fnv1a32(StateId.CanonicalName(typeof(T)));
    }

    private void EnqueueInternal(InternalEvent evt)
    {
        if (_internal.Count >= _options.QueueCapacity)
        {
            EnterFault(FaultReason.QueueOverflow, evt.State, null);
            return;
        }
        _internal.Enqueue(evt);
    }

    // ===== 処理点(§5.1) =====

    /// <summary>
    /// 処理点。所有者の [Update] から 1 回呼ぶ。① 前回以降の内部イベントと条件遷移を安定させる → ② 開始時点の外部イベントを
    /// 1 個ずつ(各々の後に安定化)→ ③ 構成の Update を外側から内側へ 1 回ずつ → ④ Update が出した要求を安定させる。
    /// </summary>
    public void Process(float deltaSeconds)
    {
        CheckThread();
        if (_inProcess || _inCommit)
        {
            throw new InvalidOperationException("状態機械の処理の途中で Process は呼べません");
        }
        if (Status is StateMachineStatus.Stopped or StateMachineStatus.Faulted)
        {
            return;
        }
        _inProcess = true;
        try
        {
            if (Status == StateMachineStatus.Starting)
            {
                _phase = 1;
                if (!EnterInitial())
                {
                    return;
                }
            }
            if (CanSkip())
            {
                return;
            }
            _phase = 1;
            Stabilize();
            _phase = 2;
            int externalCount = _external.Count; // スナップショット(処理中に届いたものは次の処理点)
            for (int i = 0; i < externalCount && Status == StateMachineStatus.Running; i++)
            {
                DispatchExternal();
                Stabilize();
            }
            if (Status != StateMachineStatus.Running)
            {
                return;
            }
            _phase = 3;
            RunUpdates(deltaSeconds);
            if (Status != StateMachineStatus.Running)
            {
                return;
            }
            _phase = 4;
            Stabilize();
        }
        finally
        {
            _inProcess = false;
            _phase = 0;
        }
    }

    private bool EnterInitial()
    {
        Status = StateMachineStatus.Running;
        _rootEnteredAt = Now;
        Record(TraceKind.MachineStarted);
        var trigger = new StateTrigger(TriggerKind.Start, default, null);
        _inCommit = true;
        try
        {
            for (int state = _def.InitialChild[0]; state >= 0; state = _def.InitialChild[state])
            {
                if (!EnterState(state, trigger))
                {
                    return false;
                }
            }
        }
        finally
        {
            _inCommit = false;
        }
        return Status == StateMachineStatus.Running;
    }

    /// <summary>何もしない個体を飛ばす(§5.12)。キューが空で、構成に Update の上書きも条件・時間の遷移も無い。</summary>
    private bool CanSkip()
    {
        if (_internal.Count > 0 || _external.Count > 0 || _def.HasEventless[0])
        {
            return false;
        }
        for (int i = 0; i < _stageCount; i++)
        {
            int state = _stages[i].State;
            if (_def.HasUpdate[state] || _def.HasEventless[state])
            {
                return false;
            }
        }
        return true;
    }

    // ===== 安定化(§5.5) =====

    private void Stabilize()
    {
        int microsteps = 0;
        while (Status == StateMachineStatus.Running)
        {
            bool moved;
            if (_internal.Count > 0)
            {
                moved = HandleInternal(_internal.Dequeue()); // 内部イベントを条件遷移より先に
            }
            else if (!TryEventless(out moved))
            {
                return; // 安定
            }
            if (Status != StateMachineStatus.Running)
            {
                return;
            }
            if (moved && ++microsteps > _options.MaxMicrostepsPerStabilize)
            {
                EnterFault(FaultReason.MicrostepLimit, LeafState, null);
                return;
            }
        }
    }

    private bool IsStageLive(int state, ulong serial, out int depth)
    {
        depth = _def.Depth[state] - 1;
        return depth >= 0 && depth < _stageCount && _stages[depth].State == state && _stages[depth].Serial == serial;
    }

    private bool HandleInternal(InternalEvent evt)
    {
        if (!IsStageLive(evt.State, evt.Serial, out int depth) || _stages[depth].Exiting)
        {
            Record(TraceKind.EventDropped, state: evt.State, serial: evt.Serial,
                trigger: evt.Kind == InternalKind.Request ? TriggerKind.Request : TriggerKind.Completion, detail: TraceDetail.Stale);
            return false;
        }
        if (evt.Kind == InternalKind.Request)
        {
            Commit(evt.State, evt.Target, new StateTrigger(TriggerKind.Request, _def.Ids[evt.State], null));
            return true;
        }
        // 完了: 発生元の段から外側へ探す(自動では上へ伝わらない。受けるのは遷移表だけ)。
        var trigger = new StateTrigger(TriggerKind.Completion, _def.Ids[evt.State], null);
        for (int d = depth; d >= -1; d--)
        {
            int state = d >= 0 ? _stages[d].State : 0;
            foreach (CompiledTransition<TOwner> t in _def.Transitions[state])
            {
                if (t.Kind != TransitionTriggerKind.Completion || t.CompletedState != evt.State)
                {
                    continue;
                }
                if (!EvaluateGuard(t))
                {
                    if (Status != StateMachineStatus.Running)
                    {
                        return false;
                    }
                    continue;
                }
                return Apply(t, state, trigger, 0);
            }
        }
        Record(TraceKind.EventUnhandled, state: evt.State, serial: evt.Serial, trigger: TriggerKind.Completion,
            detail: _def.IgnoresCompletion[evt.State] ? TraceDetail.Ignore : TraceDetail.None);
        if (!_def.IgnoresCompletion[evt.State])
        {
            ZLog.Warning($"[{Label}] {_def.NameOf(evt.State)} が完了しましたが、受ける遷移がありません"
                + "(OnCompleted の遷移を足すか、完了しても留まるなら IgnoreCompletion() を宣言してください)");
        }
        return false;
    }

    private bool TryEventless(out bool moved)
    {
        moved = false;
        double now = Now;
        for (int d = _stageCount - 1; d >= -1; d--)
        {
            int state = d >= 0 ? _stages[d].State : 0;
            if (!_def.HasEventless[state])
            {
                continue;
            }
            double elapsed = now - (d >= 0 ? _stages[d].EnteredAt : _rootEnteredAt);
            foreach (CompiledTransition<TOwner> t in _def.Transitions[state])
            {
                if (t.Kind != TransitionTriggerKind.Eventless)
                {
                    continue;
                }
                if (t.After > 0.0 && elapsed < t.After - TimeEpsilon)
                {
                    continue;
                }
                if (!EvaluateGuard(t))
                {
                    if (Status != StateMachineStatus.Running)
                    {
                        return true;
                    }
                    continue;
                }
                Commit(state, t.Target, new StateTrigger(t.After > 0.0 ? TriggerKind.Timer : TriggerKind.Eventless, default, null));
                moved = true;
                return true;
            }
        }
        return false;
    }

    private void DispatchExternal()
    {
        IEventSlot slot = _external.Dequeue();
        slot.PopToCurrent();
        var trigger = new StateTrigger(TriggerKind.Event, default, slot);
        for (int d = _stageCount - 1; d >= -1; d--)
        {
            int state = d >= 0 ? _stages[d].State : 0;
            foreach (CompiledTransition<TOwner> t in _def.Transitions[state])
            {
                if (t.Kind != TransitionTriggerKind.Event || t.EventType != slot.EventType)
                {
                    continue;
                }
                if (!EvaluateGuard(t))
                {
                    if (Status != StateMachineStatus.Running)
                    {
                        return;
                    }
                    continue;
                }
                Apply(t, state, trigger, slot.TypeKey);
                return;
            }
            if (d >= 0)
            {
                ref Stage stage = ref _stages[d];
                bool consumed;
                try
                {
                    using (stage.Scope.Activate())
                    {
                        consumed = _def.States[state]!.OnEvent(new StateContext<TOwner>(this, state, stage.Serial), new StateEvent(slot));
                    }
                }
                catch (Exception e)
                {
                    EnterFault(FaultReason.Exception, state, e);
                    return;
                }
                if (consumed)
                {
                    Record(TraceKind.EventConsumed, state: state, serial: stage.Serial, eventKey: slot.TypeKey, detail: TraceDetail.OnEvent);
                    return;
                }
            }
        }
        Record(TraceKind.EventUnhandled, eventKey: slot.TypeKey);
    }

    private bool EvaluateGuard(CompiledTransition<TOwner> t)
    {
        if (t.Guard == null)
        {
            return true;
        }
        try
        {
            return t.Guard(Owner); // 選択のその場で評価する(結果を保存しない)
        }
        catch (Exception e)
        {
            EnterFault(FaultReason.Exception, t.Source, e);
            return false;
        }
    }

    /// <summary>選ばれた遷移を実行する。構成が変わったら true。</summary>
    private bool Apply(CompiledTransition<TOwner> t, int source, in StateTrigger trigger, uint eventKey)
    {
        switch (t.Action)
        {
            case StateMachineBuilder<TOwner>.TransitionAction.GoTo:
                Commit(source, t.Target, trigger);
                return true;
            case StateMachineBuilder<TOwner>.TransitionAction.Ignore:
                Record(TraceKind.EventConsumed, state: source, eventKey: eventKey, trigger: trigger.Kind, detail: TraceDetail.Ignore);
                return false;
            case StateMachineBuilder<TOwner>.TransitionAction.Complete:
            {
                int depth = _def.Depth[source] - 1;
                Record(TraceKind.EventConsumed, state: source, eventKey: eventKey, trigger: trigger.Kind, detail: TraceDetail.Complete);
                if (depth >= 0 && depth < _stageCount)
                {
                    EnqueueInternal(new InternalEvent(InternalKind.Completion, source, _stages[depth].Serial, -1));
                }
                return false;
            }
            default:
                return false;
        }
    }

    // ===== Update(§5.7) =====

    private void RunUpdates(float deltaSeconds)
    {
        int count = _stageCount; // Update の中の Request は積まれるだけ(構成は変わらない)
        for (int i = 0; i < count && Status == StateMachineStatus.Running; i++)
        {
            ref Stage stage = ref _stages[i];
            int state = stage.State;
            if (!_def.HasUpdate[state])
            {
                continue;
            }
            try
            {
                using (stage.Scope.Activate())
                {
                    _def.States[state]!.Update(new StateContext<TOwner>(this, state, stage.Serial), deltaSeconds);
                }
            }
            catch (Exception e)
            {
                EnterFault(FaultReason.Exception, state, e);
                return;
            }
        }
    }

    // ===== 遷移の確定(§5.9) =====

    private void Commit(int source, int target, StateTrigger trigger)
    {
        int domain;
        if (target == source)
        {
            domain = _def.Parent[source]; // 自己遷移: 退出して入り直す
        }
        else if (_def.IsProperDescendant(target, source))
        {
            domain = source; // 子孫へ: 遷移元は留まる
        }
        else if (_def.IsProperDescendant(source, target))
        {
            domain = _def.Parent[target]; // 祖先へ: 遷移先を退出して入り直す
        }
        else
        {
            domain = _def.CommonAncestor(source, target);
        }
        int fromLeaf = LeafState;
        RecordTransition(source, target, trigger.Kind);

        _inCommit = true;
        _pendingFault = null;
        try
        {
            int domainDepth = _def.Depth[domain];
            for (int i = _stageCount - 1; i >= domainDepth; i--)
            {
                ExitStage(i, trigger);
                if (Status == StateMachineStatus.Faulted)
                {
                    return; // 退出の途中で異常(キューの容量超過など)。以後の Exit は呼ばない
                }
            }
            if (_pendingFault is { } fault)
            {
                _pendingFault = null;
                EnterFault(fault.Reason, fault.State, fault.Exception);
                return;
            }
            // D の直下から T へ降り、T が子を持つなら初期の子を辿って葉まで入る。
            Span<int> path = stackalloc int[_def.MaxDepth + 1];
            int length = 0;
            for (int s = target; s != domain; s = _def.Parent[s])
            {
                path[length++] = s;
            }
            for (int k = length - 1; k >= 0; k--)
            {
                if (!EnterState(path[k], trigger))
                {
                    return;
                }
            }
            for (int s = _def.InitialChild[target]; s >= 0; s = _def.InitialChild[s])
            {
                if (!EnterState(s, trigger))
                {
                    return;
                }
            }
            _previousState = fromLeaf;
        }
        finally
        {
            _inCommit = false;
            _commitState = -1;
        }
    }

    /// <summary>1 段の退出: 退出中にする → タスクのキャンセル(後始末を同期で終える)→ Exit → ローカルデータ破棄。</summary>
    private void ExitStage(int index, in StateTrigger trigger)
    {
        ref Stage stage = ref _stages[index];
        int state = stage.State;
        ulong serial = stage.Serial;
        stage.Exiting = true; // 巻き戻し中の Request / Complete は古いものとして捨てる
        Record(TraceKind.StateExit, state: state, serial: serial, trigger: trigger.Kind);
        CancelResult cancel = stage.Scope.Cancel();
        if (!cancel.IsClean)
        {
            _pendingFault ??= (FaultReason.CancellationIgnored, state, null);
        }
        _commitState = state;
        _commitSerial = serial;
        _trigger = trigger;
        try
        {
            using (stage.Scope.Activate()) // 止まったスコープ: Exit で起動したタスクはすぐにキャンセルされる
            {
                _def.States[state]!.Exit(new StateContext<TOwner>(this, state, serial));
            }
        }
        catch (Exception e)
        {
            _pendingFault ??= (FaultReason.Exception, state, e); // 記録して残りの退出を続ける
        }
        finally
        {
            _commitState = -1;
        }
        _locals[state]?.Reset();
        _stages[index] = default;
        _stageCount = index;
    }

    /// <summary>1 段の入場: 入場番号を進める → 入場時刻 → スコープ → ローカルデータ初期化 → Enter。例外なら Faulted で false。</summary>
    private bool EnterState(int state, in StateTrigger trigger)
    {
        int index = _stageCount;
        if (index != _def.Depth[state] - 1)
        {
            EnterFault(FaultReason.InvalidRuntimeState, state, null);
            return false;
        }
        TaskScope parentScope = index > 0 ? _stages[index - 1].Scope : _scope;
        ulong serial = ++_serialCounter;
        _stages[index] = new Stage
        {
            State = state,
            Serial = serial,
            EnteredAt = Now,
            Scope = parentScope.CreateChild($"{_def.NameOf(state)}#{serial}"),
        };
        _stageCount = index + 1;
        _locals[state]?.Reset();
        Record(TraceKind.StateEnter, state: state, serial: serial, trigger: trigger.Kind);
        _commitState = state;
        _commitSerial = serial;
        _trigger = trigger;
        try
        {
            using (_stages[index].Scope.Activate())
            {
                _def.States[state]!.Enter(new StateContext<TOwner>(this, state, serial));
            }
        }
        catch (Exception e)
        {
            _commitState = -1;
            EnterFault(FaultReason.Exception, state, e); // 残りの Enter を中止
            return false;
        }
        _commitState = -1;
        return Status == StateMachineStatus.Running;
    }

    // ===== 異常(§5.11) =====

    private void EnterFault(FaultReason reason, int state, Exception? exception)
    {
        if (Status == StateMachineStatus.Faulted)
        {
            return;
        }
        Status = StateMachineStatus.Faulted;
        Fault = new StateMachineFault(reason, _def.Ids[state], _def.NameOf(state), exception, SnapshotLastTransitions(), ZTime.Tick);
        Record(TraceKind.MachineFaulted, state: state);
        _scope.Abort(); // 全段のタスクを打ち切る(ユーザーコードを走らせない)。構成・ローカル・キューは残す
        string detail = $"{reason} at {_def.NameOf(state)}"
            + (exception != null ? $": {exception.GetType().Name}: {exception.Message}" : "")
            + $"; last transitions: {string.Join(", ", Fault.LastTransitions)}";
        SimulationFaults.Report(Label, detail);
        if (Debugger.IsAttached)
        {
            Debugger.Break(); // 開発時はその場で止まる
        }
    }

    // ===== 状態から(StateContext) =====

    internal bool IsStageCurrent(int state, ulong serial)
        => IsStageLive(state, serial, out int depth) && !_stages[depth].Exiting;

    internal double ElapsedOf(int state, ulong serial)
        => IsStageLive(state, serial, out int depth) ? Now - _stages[depth].EnteredAt : 0.0;

    internal CancellationToken TokenOf(int state, ulong serial)
        => IsStageLive(state, serial, out int depth) ? _stages[depth].Scope.Token : new CancellationToken(canceled: true);

    internal StateTrigger CurrentTrigger(int state, ulong serial)
    {
        if (_commitState == state && _commitSerial == serial)
        {
            return _trigger;
        }
        throw new InvalidOperationException("Trigger はその遷移の Enter / Exit の間だけ読めます(値が要るなら Enter でローカルデータへ写す)");
    }

    internal ref T LocalOf<T>(int state, ulong serial) where T : struct
    {
        if (!IsStageLive(state, serial, out _))
        {
            throw new InvalidOperationException($"{_def.NameOf(state)} を抜けた後のハンドルからローカルデータは読めません");
        }
        if (_locals[state] is not LocalSlot<T> slot)
        {
            throw new InvalidOperationException(
                $"{_def.NameOf(state)} のローカルデータの型は {_def.LocalTypes[state]?.Name ?? "(宣言なし)"} です({typeof(T).Name} ではありません)");
        }
        return ref slot.Value;
    }

    internal void RunStageTask(StateContext<TOwner> context, int state, ulong serial, Func<StateContext<TOwner>, ZnTask> body)
    {
        CheckThread();
        if (!IsStageLive(state, serial, out int depth) || _stages[depth].Exiting)
        {
            throw new InvalidOperationException($"{_def.NameOf(state)} を抜けた後のハンドルからタスクは起動できません");
        }
        ref Stage stage = ref _stages[depth];
        if (stage.HasTask)
        {
            throw new InvalidOperationException("RunTask は段ごとに 1 本です(並行が要るなら ZnTask.WhenAll / Race を 1 本の中で使う)");
        }
        stage.HasTask = true;
        Record(TraceKind.TaskStarted, state: state, serial: serial);
        using (stage.Scope.Activate())
        {
            RunStageTaskAsync(this, context, state, serial, body).Forget();
        }
    }

    private static async ZnTask RunStageTaskAsync(
        StateMachine<TOwner> machine, StateContext<TOwner> context, int state, ulong serial, Func<StateContext<TOwner>, ZnTask> body)
    {
        try
        {
            await body(context);
        }
        catch (OperationCanceledException)
        {
            machine.Record(TraceKind.TaskCanceled, state: state, serial: serial);
            return;
        }
        catch (Exception e)
        {
            machine.OnTaskFaulted(state, serial, e);
            return;
        }
        machine.OnTaskCompleted(state, serial);
    }

    private void OnTaskCompleted(int state, ulong serial)
    {
        Record(TraceKind.TaskCompleted, state: state, serial: serial);
        if (Status is StateMachineStatus.Running && IsStageCurrent(state, serial))
        {
            EnqueueInternal(new InternalEvent(InternalKind.Completion, state, serial, -1));
        }
    }

    private void OnTaskFaulted(int state, ulong serial, Exception exception)
    {
        Record(TraceKind.TaskFaulted, state: state, serial: serial);
        if (!IsStageLive(state, serial, out int depth))
        {
            return; // 既に抜けた段(打ち切り済み)
        }
        if (_stages[depth].Exiting)
        {
            _pendingFault ??= (FaultReason.Exception, state, exception); // 退出の巻き戻し中: 残りの退出の後で Faulted
            return;
        }
        EnterFault(FaultReason.Exception, state, exception);
    }

    internal void RequestCompletion(int state, ulong serial)
    {
        CheckThread();
        if (Status is StateMachineStatus.Running && IsStageCurrent(state, serial))
        {
            EnqueueInternal(new InternalEvent(InternalKind.Completion, state, serial, -1));
        }
        else
        {
            Record(TraceKind.EventDropped, state: state, serial: serial, trigger: TriggerKind.Completion, detail: TraceDetail.Stale);
        }
    }

    internal void RequestTransition(int state, ulong serial, Type targetType)
    {
        CheckThread();
        int target = _def.IndexOf(targetType);
        if (Status is StateMachineStatus.Running && IsStageCurrent(state, serial))
        {
            EnqueueInternal(new InternalEvent(InternalKind.Request, state, serial, target));
        }
        else
        {
            Record(TraceKind.EventDropped, state: state, serial: serial, trigger: TriggerKind.Request, detail: TraceDetail.Stale);
        }
    }

    // ===== Trace =====

    private void Record(TraceKind kind, int state = -1, ulong serial = 0, int target = -1, uint eventKey = 0,
        TriggerKind trigger = TriggerKind.None, TraceDetail detail = TraceDetail.None)
    {
        Trace.Add(new TraceRecord(
            ZTime.Tick,
            _phase,
            kind,
            state >= 0 ? _def.Ids[state] : default,
            serial,
            target >= 0 ? _def.Ids[target] : default,
            eventKey,
            trigger,
            detail));
    }

    private void RecordTransition(int source, int target, TriggerKind trigger)
    {
        Record(TraceKind.TransitionTaken, state: source, target: target, trigger: trigger);
        _lastTransitions[_lastTransitionNext] = $"{_def.NameOf(source)} → {_def.NameOf(target)} ({trigger})";
        _lastTransitionNext = (_lastTransitionNext + 1) % LastTransitionCapacity;
        _lastTransitionCount = Math.Min(_lastTransitionCount + 1, LastTransitionCapacity);
    }

    private string[] SnapshotLastTransitions()
    {
        var result = new string[_lastTransitionCount];
        int start = (_lastTransitionNext - _lastTransitionCount + LastTransitionCapacity) % LastTransitionCapacity;
        for (int i = 0; i < _lastTransitionCount; i++)
        {
            result[i] = _lastTransitions[(start + i) % LastTransitionCapacity];
        }
        return result;
    }

    /// <summary>Trace を読める形で(`fsm.trace`)。</summary>
    public string FormatTrace() => Trace.Format(Definition.NameOf, EventName);

    private string EventName(uint key)
    {
        foreach (IEventSlot slot in _eventSlots.Values)
        {
            if (slot.TypeKey == key)
            {
                return slot.EventType.Name;
            }
        }
        foreach (CompiledTransition<TOwner>[] list in _def.Transitions)
        {
            foreach (CompiledTransition<TOwner> t in list)
            {
                if (t.EventType != null && StateId.Fnv1a32(StateId.CanonicalName(t.EventType)) == key)
                {
                    return t.EventType.Name;
                }
            }
        }
        return key.ToString("x8");
    }

    /// <summary>今の状態を読める形で(`fsm.state`)。</summary>
    public string DescribeState()
    {
        var output = new StringBuilder();
        output.Append(Label).Append(": ").Append(Status).Append('\n');
        double now = Now;
        for (int i = 0; i < _stageCount; i++)
        {
            Stage stage = _stages[i];
            output.Append(new string(' ', (i + 1) * 2)).Append(_def.NameOf(stage.State)).Append('#').Append(stage.Serial)
                .Append("  滞在 ").Append((now - stage.EnteredAt).ToString("F3", CultureInfo.InvariantCulture)).Append('s');
            if (_locals[stage.State] is { } local)
            {
                output.Append("  local=").Append(FormatStruct(local.Boxed));
            }
            output.Append('\n');
        }
        output.Append("  内部キュー ").Append(_internal.Count).Append(" / 外部キュー ").Append(_external.Count).Append('\n');
        if (Fault is { } fault)
        {
            output.Append("  Fault: ").Append(fault.Reason).Append(" at ").Append(fault.StateName).Append('\n');
        }
        return output.ToString();
    }

    // ===== [SimState](§8) =====

    /// <summary>
    /// スナップショット(<c>game.state</c>)へ書く: 状態・異常の理由・構成(StateId・入場番号・入場時刻)・直前の状態・
    /// 各段のローカルデータ・内部と外部のキュー。タスクの実行状態・Trace は入れない。
    /// </summary>
    public void WriteSimStateJson(Utf8JsonWriter writer, string name)
    {
        writer.WriteStartObject(name);
        writer.WriteString("status", Status.ToString());
        if (Fault is { } fault)
        {
            writer.WriteString("faultReason", fault.Reason.ToString());
        }
        writer.WriteStartArray("path");
        for (int i = 0; i < _stageCount; i++)
        {
            Stage stage = _stages[i];
            writer.WriteStartObject();
            writer.WriteString("state", _def.NameOf(stage.State));
            writer.WriteString("id", _def.Ids[stage.State].ToString());
            writer.WriteNumber("serial", stage.Serial);
            writer.WriteNumber("enteredAt", stage.EnteredAt);
            if (_locals[stage.State] is { } local)
            {
                writer.WriteStartObject("local");
                foreach ((string field, object? value) in StructFields(local.Boxed))
                {
                    SimStateFormat.WriteJson(writer, field, value);
                }
                writer.WriteEndObject();
            }
            writer.WriteEndObject();
        }
        writer.WriteEndArray();
        writer.WriteString("previous", _previousState > 0 ? _def.NameOf(_previousState) : "");
        writer.WriteStartArray("internal");
        foreach (InternalEvent evt in _internal)
        {
            writer.WriteStringValue($"{evt.Kind}:{_def.NameOf(evt.State)}#{evt.Serial}" + (evt.Target >= 0 ? $"→{_def.NameOf(evt.Target)}" : ""));
        }
        writer.WriteEndArray();
        writer.WriteStartArray("external");
        foreach (string text in DescribeExternalQueue())
        {
            writer.WriteStringValue(text);
        }
        writer.WriteEndArray();
        writer.WriteEndObject();
    }

    /// <summary>ハッシュへ入れる正準な文字列(§8 の「入れる」列)。</summary>
    public string FormatSimStateForHash()
    {
        var output = new StringBuilder();
        output.Append((int)Status).Append('|').Append(Fault != null ? (int)Fault.Reason : -1).Append('|');
        for (int i = 0; i < _stageCount; i++)
        {
            Stage stage = _stages[i];
            output.Append(_def.Ids[stage.State]).Append(':').Append(stage.Serial).Append(':').Append(SimStateFormat.ForHash(stage.EnteredAt));
            if (_locals[stage.State] is { } local)
            {
                output.Append('{');
                foreach ((string field, object? value) in StructFields(local.Boxed))
                {
                    output.Append(field).Append('=').Append(SimStateFormat.ForHash(value)).Append(';');
                }
                output.Append('}');
            }
            output.Append('/');
        }
        output.Append('|').Append(_previousState > 0 ? _def.Ids[_previousState].ToString() : "-").Append('|');
        foreach (InternalEvent evt in _internal)
        {
            output.Append((int)evt.Kind).Append(':').Append(_def.Ids[evt.State]).Append(':').Append(evt.Serial).Append(':').Append(evt.Target).Append(';');
        }
        output.Append('|');
        foreach (string text in DescribeExternalQueue(forHash: true))
        {
            output.Append(text).Append(';');
        }
        return output.ToString();
    }

    private List<string> DescribeExternalQueue(bool forHash = false)
    {
        // 外部キューの順(型ごとの輪を、全体の順に読む)。
        var result = new List<string>();
        var cursors = new Dictionary<IEventSlot, IEnumerator<object?>>();
        foreach (IEventSlot slot in _external)
        {
            if (!cursors.TryGetValue(slot, out IEnumerator<object?>? cursor))
            {
                cursor = slot.PendingBoxed.GetEnumerator();
                cursors[slot] = cursor;
            }
            object? value = cursor.MoveNext() ? cursor.Current : null;
            string text = slot.EventType.Name + (forHash ? "{" : "(");
            foreach ((string field, object? fieldValue) in StructFields(value))
            {
                text += field + "=" + (forHash ? SimStateFormat.ForHash(fieldValue) : Convert.ToString(fieldValue, CultureInfo.InvariantCulture)) + ",";
            }
            result.Add(text + (forHash ? "}" : ")"));
        }
        return result;
    }

    private static IEnumerable<(string Name, object? Value)> StructFields(object? value)
    {
        if (value == null)
        {
            yield break;
        }
        // ツール経路(スナップショット)だけで使う。毎フレームの経路ではない。
        FieldInfo[] fields = value.GetType().GetFields(BindingFlags.Public | BindingFlags.NonPublic | BindingFlags.Instance);
        Array.Sort(fields, static (a, b) => string.CompareOrdinal(a.Name, b.Name));
        foreach (FieldInfo field in fields)
        {
            yield return (field.Name, field.GetValue(value));
        }
    }

    private static string FormatStruct(object? value)
    {
        var parts = new List<string>();
        foreach ((string name, object? field) in StructFields(value))
        {
            parts.Add($"{name}={Convert.ToString(field, CultureInfo.InvariantCulture)}");
        }
        return "{" + string.Join(", ", parts) + "}";
    }

    private void CheckThread()
    {
        if (Environment.CurrentManagedThreadId != _threadId)
        {
            throw new InvalidOperationException("状態機械はシミュレーションのスレッドからだけ操作できます");
        }
    }
}
