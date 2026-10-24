using System.Text;

namespace Zen.StateMachine;

/// <summary>Trace の記録の種類(Docs/Design/StateMachine.md §9)。</summary>
public enum TraceKind : byte
{
    MachineStarted,
    MachineStopped,
    MachineFaulted,
    MachineRestarted,
    StateEnter,
    StateExit,
    EventQueued,
    EventDropped,
    EventRejected,
    EventConsumed,
    EventUnhandled,
    TransitionTaken,
    TaskStarted,
    TaskCompleted,
    TaskCanceled,
    TaskFaulted,
}

/// <summary>記録の補足(捨てた・拒否した理由など)。</summary>
public enum TraceDetail : byte
{
    None,
    Stale,
    Restart,
    Faulted,
    Stopped,
    Ignore,
    OnEvent,
    Complete,
}

/// <summary>
/// Trace の 1 行。時間軸は simulation tick。<see cref="Phase"/> は処理点の中の段階(1〜4。0 = 処理点の外 = タスクの完了など)。
/// 名前は記録に入れない(表示時に定義から引く)。
/// </summary>
public readonly record struct TraceRecord(
    ulong Tick,
    byte Phase,
    TraceKind Kind,
    StateId State,
    ulong Serial,
    StateId Target,
    uint EventTypeKey,
    TriggerKind Trigger,
    TraceDetail Detail);

/// <summary>1 機械の直近の Trace(輪。既定 256 件)。</summary>
public sealed class StateMachineTrace
{
    private readonly TraceRecord[] _ring;
    private int _next;
    private int _count;

    internal StateMachineTrace(int capacity) => _ring = new TraceRecord[Math.Max(1, capacity)];

    public int Count => _count;

    internal void Add(in TraceRecord record)
    {
        _ring[_next] = record;
        _next = (_next + 1) % _ring.Length;
        if (_count < _ring.Length)
        {
            _count++;
        }
    }

    internal void Clear()
    {
        _next = 0;
        _count = 0;
    }

    /// <summary>古い順の記録。</summary>
    public TraceRecord[] ToArray()
    {
        var result = new TraceRecord[_count];
        int start = (_next - _count + _ring.Length) % _ring.Length;
        for (int i = 0; i < _count; i++)
        {
            result[i] = _ring[(start + i) % _ring.Length];
        }
        return result;
    }

    /// <summary>読める形に整える(`fsm.trace` と同じ形)。</summary>
    public string Format(Func<StateId, string> nameOf, Func<uint, string>? eventNameOf = null)
    {
        var output = new StringBuilder();
        foreach (TraceRecord r in ToArray())
        {
            output.Append("Tick ").Append(r.Tick).Append(' ');
            output.Append(r.Phase == 0 ? "-" : r.Phase.ToString()).Append("  ");
            output.Append(r.Kind.ToString().PadRight(16));
            switch (r.Kind)
            {
                case TraceKind.TransitionTaken:
                    output.Append(nameOf(r.State)).Append(" → ").Append(nameOf(r.Target)).Append("  (").Append(r.Trigger).Append(')');
                    break;
                case TraceKind.EventQueued:
                case TraceKind.EventUnhandled:
                case TraceKind.EventRejected:
                case TraceKind.EventConsumed:
                case TraceKind.EventDropped:
                    if (r.EventTypeKey != 0)
                    {
                        output.Append(eventNameOf?.Invoke(r.EventTypeKey) ?? r.EventTypeKey.ToString("x8"));
                    }
                    else
                    {
                        output.Append(r.Trigger);
                    }
                    if (r.State.Value != 0)
                    {
                        output.Append(" @ ").Append(nameOf(r.State)).Append('#').Append(r.Serial);
                    }
                    break;
                default:
                    if (r.State.Value != 0)
                    {
                        output.Append(nameOf(r.State)).Append('#').Append(r.Serial);
                    }
                    break;
            }
            if (r.Detail != TraceDetail.None)
            {
                output.Append("  [").Append(r.Detail).Append(']');
            }
            output.Append('\n');
        }
        return output.ToString();
    }
}
