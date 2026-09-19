namespace ZenEditor.UndoRedo;

/// <summary>
/// A reversible logical model change. Validate before mutation; Undo/Redo should not throw after mutation.
/// Any execution or replay failure faults the history because arbitrary callbacks can partially mutate state.
/// Restore state here; publish model integration notifications through IUndoRedo.Completed after recording.
/// Metadata getters and merge implementations must be pure and must not throw.
/// Recorded change instances and their captured state must remain immutable.
/// </summary>
public interface IUndoChange
{
    string Label { get; }
    bool AffectsContent { get; }
    void Undo();
    void Redo();
}

/// <summary>Optional adjacent-change compression, used only inside a coalescing scope.</summary>
public interface IMergeableUndoChange : IUndoChange
{
    bool TryMerge(IUndoChange newer, out IUndoChange merged);
}

/// <summary>Optional no-op detection. An empty change has no observable logical effect when replayed.</summary>
public interface IUndoChangeState
{
    bool IsEmpty { get; }
}

/// <summary>Optional model-independent identity for consumers of completed changes.</summary>
public interface ITargetedUndoChange : IUndoChange
{
    object Target { get; }
    object PropertyKey { get; }
}

/// <summary>
/// Optional post-record model notification. Called for every edit (also inside a scope) and after replay
/// has restored the complete unit. Exceptions are reported as observer errors without faulting history.
/// </summary>
public interface IUndoChangeNotification
{
    void NotifyApplied(UndoOrigin origin);
}

public sealed class DelegateUndoChange : IUndoChange
{
    private readonly Action _undo;
    private readonly Action _redo;
    public DelegateUndoChange(string label, Action undo, Action redo, bool affectsContent = true)
    {
        ArgumentNullException.ThrowIfNull(label);
        ArgumentNullException.ThrowIfNull(undo);
        ArgumentNullException.ThrowIfNull(redo);
        Label = label;
        _undo = undo;
        _redo = redo;
        AffectsContent = affectsContent;
    }
    public string Label { get; }
    public bool AffectsContent { get; }
    public void Undo() => _undo();
    public void Redo() => _redo();
}
