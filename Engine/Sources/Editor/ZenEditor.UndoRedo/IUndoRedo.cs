namespace ZenEditor.UndoRedo;

public readonly record struct HistoryEntry(string Label, int ChangeCount = 1, bool AffectsContent = true);

/// <summary>A document-owned, single-threaded editing history. Calls from notifications are rejected.</summary>
public interface IUndoRedo
{
    bool CanUndo { get; }
    bool CanRedo { get; }
    bool IsRestoring { get; }
    /// <summary>A scope, batch or transaction is open (an interactive gesture may still be in progress).</summary>
    bool IsComposing => false;
    bool IsDirty { get; }
    bool IsFaulted { get; }
    IReadOnlyList<HistoryEntry> History { get; }
    int AppliedCount { get; }
    IReadOnlyList<Exception> ObserverErrors { get; }
    event Action? Changed;
    event Action<UndoCompletedEventArgs>? Completed;
    event Action<Exception>? ObserverFailed;

    /// <summary>Apply a change and record it before publishing notifications.</summary>
    void Execute(IUndoChange change);
    /// <summary>Record an already-applied change. Never use during replay or a notification.</summary>
    void Record(IUndoChange change);
    /// <summary>Compatibility API for an already-applied change. Calls during replay are ignored.</summary>
    void Push(string label, Action undo, Action redo, bool affectsContent = true);
    void BeginBatch(string label);
    void EndBatch();
    /// <summary>Auto-commits on Dispose, including exceptional exits. Use a transaction for cancellation.</summary>
    IDisposable BeginScope(string label);
    IDisposable BeginCoalescingScope(string label);
    IUndoTransaction BeginTransaction(string label, bool coalesce = false);
    void Undo();
    void Redo();
    void JumpTo(int appliedCount);
    /// <summary>Discard history and establish the current model as a clean baseline. Caller must repair any faulted model first.</summary>
    void Clear();
    SavePoint CaptureSavePoint();
    void MarkSaved(SavePoint savePoint);
}

public interface IUndoTransaction : IDisposable
{
    void Commit();
    void Rollback();
}

/// <summary>Opaque revision captured alongside serialized content; pass it back only after that save succeeds.</summary>
public readonly struct SavePoint
{
    internal SavePoint(object owner, long revision) { Owner = owner; Revision = revision; }
    internal object? Owner { get; }
    internal long Revision { get; }
}

public enum UndoOrigin { Edit, Undo, Redo, Rollback }

/// <summary>Reports completed changes. Consumers read the resulting model; this is not a replayable network patch.</summary>
public sealed class UndoCompletedEventArgs : EventArgs
{
    internal UndoCompletedEventArgs(UndoOrigin origin, string label, IReadOnlyList<IUndoChange> changes)
    {
        Origin = origin;
        Label = label;
        Changes = Array.AsReadOnly(changes.ToArray());
        AffectsContent = Changes.Any(change => change.AffectsContent);
    }
    public UndoOrigin Origin { get; }
    public string Label { get; }
    public IReadOnlyList<IUndoChange> Changes { get; }
    public bool AffectsContent { get; }
}
