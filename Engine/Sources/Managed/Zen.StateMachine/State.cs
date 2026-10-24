using ZenManaged;

namespace Zen.StateMachine;

/// <summary>
/// 状態(Docs/Design/StateMachine.md §4.2)。**インスタンスフィールドを持たない**(定義が 1 つだけ作り、全個体で共有する)。
/// 個体ごとの値はローカルデータ(<see cref="StateContext{TOwner}.Local{T}"/>)か所有者に置く。
/// 遷移は遷移表で宣言するのが基本で、コードから遷移したいときは <see cref="StateContext{TOwner}.Request{TState}"/>。
/// </summary>
public abstract class State<TOwner> where TOwner : class
{
    /// <summary>入場。タスクは <see cref="StateContext{TOwner}.RunTask"/> で起動する(退出で止まる)。</summary>
    public virtual void Enter(StateContext<TOwner> s) { }

    /// <summary>処理点ごとに高々 1 回(構成の外側から内側へ)。入ったばかりの状態は次の処理点から。</summary>
    public virtual void Update(StateContext<TOwner> s, float deltaSeconds) { }

    /// <summary>退出。この状態のタスクは止まり、後始末(finally)も済んでいる。</summary>
    public virtual void Exit(StateContext<TOwner> s) { }

    /// <summary>遷移表で決まらなかった外部イベントへの反応。true で消費(祖先へ伝えない)。</summary>
    public virtual bool OnEvent(StateContext<TOwner> s, in StateEvent e) => false;
}

/// <summary>遷移のきっかけの種類(§5.10)。</summary>
public enum TriggerKind : byte
{
    None,
    /// <summary>外部イベント(中身は <see cref="StateTrigger.TryGet{T}"/>)。</summary>
    Event,
    /// <summary>When だけの遷移。</summary>
    Eventless,
    /// <summary>After。</summary>
    Timer,
    /// <summary>StateCompleted。</summary>
    Completion,
    /// <summary>Request。</summary>
    Request,
    /// <summary>初期構成への入場(Start / Restart)。</summary>
    Start,
    /// <summary>Stop による退出。</summary>
    Stop,
}

/// <summary>遷移のきっかけ(§5.10)。そのマイクロステップの Exit / Enter の間だけ有効。</summary>
public readonly struct StateTrigger
{
    private readonly IEventSlot? _event;

    internal StateTrigger(TriggerKind kind, StateId source, IEventSlot? eventSlot)
    {
        Kind = kind;
        Source = source;
        _event = eventSlot;
    }

    public TriggerKind Kind { get; }

    /// <summary>Completion なら完了した状態、Request なら要求した状態。</summary>
    public StateId Source { get; }

    /// <summary>外部イベントの型(Event のときだけ)。</summary>
    public Type? EventType => _event?.EventType;

    /// <summary>外部イベントの値のコピーを取る(型が違えば false)。</summary>
    public bool TryGet<T>(out T value)
    {
        if (_event is EventSlot<T> slot)
        {
            value = slot.Current;
            return true;
        }
        value = default!;
        return false;
    }
}

/// <summary><see cref="State{TOwner}.OnEvent"/> に渡る外部イベント。</summary>
public readonly struct StateEvent
{
    private readonly IEventSlot _slot;

    internal StateEvent(IEventSlot slot) => _slot = slot;

    public Type EventType => _slot.EventType;

    public bool Is<T>() => _slot is EventSlot<T>;

    public bool TryGet<T>(out T value)
    {
        if (_slot is EventSlot<T> slot)
        {
            value = slot.Current;
            return true;
        }
        value = default!;
        return false;
    }
}

/// <summary>
/// 状態から機械へのハンドル(§4.2)。ref struct ではない値型なので async へ持ち越せる。入場ごとの番号を持ち、
/// その段を抜けた後のハンドルからの <see cref="Request{TState}"/> / <see cref="Complete"/> は無視される(Trace に出る)。
/// </summary>
public readonly struct StateContext<TOwner> where TOwner : class
{
    private readonly StateMachine<TOwner> _machine;
    private readonly int _state;
    private readonly ulong _serial;

    internal StateContext(StateMachine<TOwner> machine, int state, ulong serial)
    {
        _machine = machine;
        _state = state;
        _serial = serial;
    }

    /// <summary>所有者(状態が触るものは所有者から辿る。§4.3)。</summary>
    public TOwner Owner => _machine.Owner;

    public StateMachine<TOwner> Machine => _machine;

    public StateId StateId => _machine.Definition.Compiled.Ids[_state];

    /// <summary>入場番号(この状態に入るたびに進む。機械の中で単調増加)。</summary>
    public ulong EntrySerial => _serial;

    /// <summary>このハンドルの段がまだ構成にあり、退出中でないか。</summary>
    public bool IsCurrent => _machine.IsStageCurrent(_state, _serial);

    /// <summary>この段の滞在時間(所有者の時計・秒。§5.6.1)。</summary>
    public double ElapsedSeconds => _machine.ElapsedOf(_state, _serial);

    /// <summary>この段の寿命のトークン(退出でキャンセル。.NET の Task 側へ段の寿命を渡すとき用。渡さなくても段のタスクは止まる)。</summary>
    public CancellationToken CancellationToken => _machine.TokenOf(_state, _serial);

    /// <summary>遷移のきっかけ(Enter / Exit の間だけ有効。それ以外で読むと例外)。</summary>
    public StateTrigger Trigger => _machine.CurrentTrigger(_state, _serial);

    /// <summary>ローカルデータ(<c>WithLocal&lt;T&gt;()</c> で宣言した型)。個体が生きている間、記憶域は動かない。</summary>
    public ref T Local<T>() where T : struct => ref _machine.LocalOf<T>(_state, _serial);

    /// <summary>この段のタスクを起動する(段ごとに 1 本。完了で StateCompleted、退出でキャンセル、例外で機械が Faulted)。</summary>
    public void RunTask(Func<StateContext<TOwner>, ZnTask> body) => _machine.RunStageTask(this, _state, _serial, body);

    /// <summary>この段の完了(StateCompleted)を内部キューへ積む(タスクを使わない状態の完了)。</summary>
    public void Complete() => _machine.RequestCompletion(_state, _serial);

    /// <summary>この段から <typeparamref name="TState"/> への遷移を要求する(内部キューへ積む。ガードで止められない)。</summary>
    public void Request<TState>() where TState : State<TOwner> => _machine.RequestTransition(_state, _serial, typeof(TState));
}

// ===== 外部イベントの格納(型ごとの輪。値はボックス化しない) =====

internal interface IEventSlot
{
    Type EventType { get; }

    uint TypeKey { get; }

    /// <summary>次の値を取り出して Current にする。</summary>
    void PopToCurrent();

    int PendingCount { get; }

    void Clear();

    object? CurrentBoxed { get; }

    IEnumerable<object?> PendingBoxed { get; }
}

internal sealed class EventSlot<T> : IEventSlot
{
    private static readonly uint Key = StateId.Fnv1a32(StateId.CanonicalName(typeof(T)));
    private T[] _items = new T[4];
    private int _head;
    private int _count;

    public T Current = default!;

    public Type EventType => typeof(T);

    public uint TypeKey => Key;

    public int PendingCount => _count;

    public object? CurrentBoxed => Current;

    public IEnumerable<object?> PendingBoxed
    {
        get
        {
            for (int i = 0; i < _count; i++)
            {
                yield return _items[(_head + i) % _items.Length];
            }
        }
    }

    public void Push(in T value)
    {
        if (_count == _items.Length)
        {
            var grown = new T[_items.Length * 2];
            for (int i = 0; i < _count; i++)
            {
                grown[i] = _items[(_head + i) % _items.Length];
            }
            _items = grown;
            _head = 0;
        }
        _items[(_head + _count) % _items.Length] = value;
        _count++;
    }

    public void PopToCurrent()
    {
        Current = _items[_head];
        _items[_head] = default!;
        _head = (_head + 1) % _items.Length;
        _count--;
    }

    public void Clear()
    {
        Array.Clear(_items);
        _head = 0;
        _count = 0;
        Current = default!;
    }
}
