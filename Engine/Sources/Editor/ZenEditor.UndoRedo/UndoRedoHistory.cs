namespace ZenEditor.UndoRedo;

/// <summary>
/// A dependency-free history owned by one editing session. Scopes compose in LIFO order;
/// committed child scopes remain compression boundaries so their rollback snapshots cannot be overwritten.
/// </summary>
public sealed partial class UndoRedoHistory : IUndoRedo
{
    private readonly List<Unit> _history = [];
    private readonly List<Frame> _frames = [];
    private object _saveOwner = new();
    private readonly int _threadId = Environment.CurrentManagedThreadId;
    private long _nextRevision;
    private long _revision;
    private long _savedRevision;
    private bool _executing;
    private bool _notifying;

    public bool IsComposing => _frames.Count > 0;
    public bool CanUndo => !IsFaulted && _frames.Count == 0 && AppliedCount > 0;
    public bool CanRedo => !IsFaulted && _frames.Count == 0 && AppliedCount < _history.Count;
    public bool IsRestoring { get; private set; }
    public bool IsDirty => IsFaulted || _revision != _savedRevision;
    public bool IsFaulted { get; private set; }
    public int AppliedCount { get; private set; }
    public IReadOnlyList<HistoryEntry> History => _history.Select(unit =>
        new HistoryEntry(unit.Label, Flatten(unit.Changes).Count, unit.Before != unit.After)).ToArray();

    public void Execute(IUndoChange change)
    {
        EnsureMutable();
        ArgumentNullException.ThrowIfNull(change);
        _executing = true;
        try { change.Redo(); }
        catch
        {
            IsFaulted = true;
            throw;
        }
        finally
        {
            _executing = false;
            if (IsFaulted) PublishChanged();
        }
        RecordApplied(change);
    }

    public void Record(IUndoChange change)
    {
        EnsureMutable();
        ArgumentNullException.ThrowIfNull(change);
        RecordApplied(change);
    }

    public void Push(string label, Action undo, Action redo, bool affectsContent = true)
    {
        // Older model setters call Push during replay. Keep their suppression behavior;
        // notification callbacks must still fail rather than silently dropping an edit.
        if (IsRestoring && !_notifying) return;
        Record(new DelegateUndoChange(label, undo, redo, affectsContent));
    }

    private void RecordApplied(IUndoChange change)
    {
        try { RecordCore(change); }
        catch
        {
            // The model has already changed. A broken custom metadata/merge implementation
            // must not leave this history reporting that it is still safe to replay.
            IsFaulted = true;
            PublishChanged();
            throw;
        }
    }

    private void RecordCore(IUndoChange change)
    {
        if (change is IUndoChangeState { IsEmpty: true })
        {
            PublishApplied([change], UndoOrigin.Edit);
            return;
        }
        long before = _revision;
        bool wasDirty = IsDirty;
        if (change.AffectsContent) _revision = ++_nextRevision;
        if (_frames.Count > 0)
        {
            Frame frame = _frames[^1];
            if (frame.Coalesce && frame.Changes.Count > 0
                && frame.Changes[^1] is IMergeableUndoChange previous
                && previous.TryMerge(change, out IUndoChange merged))
            {
                if (merged is IUndoChangeState { IsEmpty: true }) frame.Changes.RemoveAt(frame.Changes.Count - 1);
                else frame.Changes[^1] = merged;
            }
            else frame.Changes.Add(change);
            if (!frame.Changes.Any(item => item.AffectsContent)) _revision = frame.Before;
            PublishApplied([change], UndoOrigin.Edit);
            if (wasDirty != IsDirty) PublishChanged();
            return;
        }
        Append(new Unit(change.Label, [change], before, _revision));
        PublishApplied([change], UndoOrigin.Edit);
        PublishCompleted(UndoOrigin.Edit, change.Label, [change]);
    }

    private void Append(Unit unit)
    {
        if (AppliedCount < _history.Count) _history.RemoveRange(AppliedCount, _history.Count - AppliedCount);
        _history.Add(unit);
        AppliedCount++;
    }

    public void Undo()
    {
        EnsureMutable();
        if (!CanUndo) return;
        Replay(_history[AppliedCount - 1], undo: true);
    }

    public void Redo()
    {
        EnsureMutable();
        if (!CanRedo) return;
        Replay(_history[AppliedCount], undo: false);
    }

    private void Replay(Unit unit, bool undo)
    {
        IReadOnlyList<IUndoChange> changes = Flatten(unit.Changes, reverse: undo);
        Restore(changes, undo);
        AppliedCount += undo ? -1 : 1;
        _revision = undo ? unit.Before : unit.After;
        UndoOrigin origin = undo ? UndoOrigin.Undo : UndoOrigin.Redo;
        PublishApplied(changes, origin);
        PublishCompleted(origin, unit.Label, changes);
    }

    private void Restore(IReadOnlyList<IUndoChange> changes, bool undo)
    {
        IsRestoring = true;
        try
        {
            foreach (IUndoChange change in changes)
            {
                if (undo) change.Undo();
                else change.Redo();
            }
        }
        catch
        {
            // A user callback may mutate and then throw. Do not move the cursor or attempt
            // unsafe compensation; retain the entry and require explicit model recovery.
            IsFaulted = true;
            throw;
        }
        finally
        {
            IsRestoring = false;
            if (IsFaulted) PublishChanged();
        }
    }

    public void JumpTo(int appliedCount)
    {
        EnsureMutable();
        if (_frames.Count > 0) return;
        int target = Math.Clamp(appliedCount, 0, _history.Count);
        while (AppliedCount > target) Replay(_history[AppliedCount - 1], undo: true);
        while (AppliedCount < target) Replay(_history[AppliedCount], undo: false);
    }

    public void Clear()
    {
        EnsureMutable(allowFaulted: true);
        if (_frames.Count > 0 && !IsFaulted) throw new InvalidOperationException("Cannot clear an open editing scope.");
        foreach (Frame frame in _frames) frame.Closed = true;
        _frames.Clear();
        _history.Clear();
        AppliedCount = 0;
        IsFaulted = false;
        _saveOwner = new object();
        _revision = ++_nextRevision;
        _savedRevision = _revision;
        PublishChanged();
    }

    public SavePoint CaptureSavePoint()
    {
        EnsureMutable();
        return new SavePoint(_saveOwner, _revision);
    }

    public void MarkSaved(SavePoint savePoint)
    {
        EnsureMutable();
        if (!ReferenceEquals(savePoint.Owner, _saveOwner))
            throw new ArgumentException("Save point belongs to a different history.", nameof(savePoint));
        _savedRevision = savePoint.Revision;
        PublishChanged();
    }

    private void EnsureMutable(bool allowFaulted = false)
    {
        if (Environment.CurrentManagedThreadId != _threadId)
            throw new InvalidOperationException("History must be accessed on its owning editing thread.");
        if (_notifying || _executing || IsRestoring)
            throw new InvalidOperationException("Reentrant history mutation is not supported.");
        if (IsFaulted && !allowFaulted)
            throw new InvalidOperationException("History is faulted. Repair or reload the model, then Clear the history.");
    }

    private static IReadOnlyList<IUndoChange> Flatten(IReadOnlyList<IUndoChange> changes, bool reverse = false)
    {
        var flattened = new List<IUndoChange>();
        void Add(IUndoChange change)
        {
            if (change is GroupChange group)
                foreach (IUndoChange child in group.Changes) Add(child);
            else flattened.Add(change);
        }
        foreach (IUndoChange change in changes) Add(change);
        if (reverse) flattened.Reverse();
        return flattened.AsReadOnly();
    }

    private sealed record Unit(string Label, IReadOnlyList<IUndoChange> Changes, long Before, long After);
}
