namespace ZenEditor.UndoRedo;

public sealed partial class UndoRedoHistory
{
    public void BeginBatch(string label) => Open(label, coalesce: false, manual: true);

    public void EndBatch()
    {
        EnsureMutable();
        if (_frames.Count == 0) return;
        Frame frame = _frames[^1];
        if (!frame.Manual) throw new InvalidOperationException("Close nested scopes before ending the batch.");
        Close(frame, commit: true);
    }

    public IDisposable BeginScope(string label) => new Scope(this, Open(label, coalesce: false), transaction: false);

    public IDisposable BeginCoalescingScope(string label) => new Scope(this, Open(label, coalesce: true), transaction: false);

    public IUndoTransaction BeginTransaction(string label, bool coalesce = false)
        => new Scope(this, Open(label, coalesce), transaction: true);

    private Frame Open(string label, bool coalesce, bool manual = false)
    {
        EnsureMutable();
        ArgumentNullException.ThrowIfNull(label);
        bool couldUndo = CanUndo;
        bool couldRedo = CanRedo;
        var frame = new Frame(label, coalesce, manual, _revision);
        _frames.Add(frame);
        if (couldUndo != CanUndo || couldRedo != CanRedo) PublishChanged();
        return frame;
    }

    // Closes requested while the history is publishing, executing or replaying. A scope owner cannot
    // choose when its UI is torn down: an observer that rebuilds a panel makes the focused editor end
    // its gesture inside the notification. Rejecting that close would leave the frame open forever,
    // and an open frame silently disables Undo/Redo and swallows every later edit into itself.
    private readonly List<(Frame Frame, bool Commit)> _deferredCloses = [];
    private bool _drainingCloses;

    private void Close(Frame frame, bool commit)
    {
        if (frame.Closed) return;
        if (_notifying || _executing || IsRestoring)
        {
            if (Environment.CurrentManagedThreadId != _threadId)
                throw new InvalidOperationException("History must be accessed on its owning editing thread.");
            if (!_deferredCloses.Any(pending => ReferenceEquals(pending.Frame, frame)))
                _deferredCloses.Add((frame, commit));
            return;
        }
        EnsureMutable();
        if (_frames.Count == 0 || !ReferenceEquals(_frames[^1], frame))
            throw new InvalidOperationException("Editing scopes must close in reverse order.");
        if (!commit && frame.Changes.Count > 0)
        {
            IReadOnlyList<IUndoChange> reversed = Flatten(frame.Changes, reverse: true);
            Restore(reversed, undo: true);
            _revision = frame.Before;
            _frames.RemoveAt(_frames.Count - 1);
            frame.Closed = true;
            PublishApplied(reversed, UndoOrigin.Rollback);
            PublishCompleted(UndoOrigin.Rollback, frame.Label, reversed);
            return;
        }
        _frames.RemoveAt(_frames.Count - 1);
        frame.Closed = true;
        if (frame.Changes.Count == 0)
        {
            if (_frames.Count == 0) PublishChanged();
            return;
        }
        if (_frames.Count > 0)
        {
            // Keep the child as a boundary, even if it contains only one mergeable change.
            _frames[^1].Changes.Add(new GroupChange(frame.Label, frame.Changes.ToArray()));
            return;
        }
        Append(new Unit(frame.Label, frame.Changes.ToArray(), frame.Before, _revision));
        PublishCompleted(UndoOrigin.Edit, frame.Label, Flatten(frame.Changes));
    }

    private sealed class Frame(string label, bool coalesce, bool manual, long before)
    {
        public string Label { get; } = label;
        public bool Coalesce { get; } = coalesce;
        public bool Manual { get; } = manual;
        public long Before { get; } = before;
        public List<IUndoChange> Changes { get; } = [];
        public bool Closed { get; set; }
    }

    private sealed class Scope(UndoRedoHistory owner, Frame frame, bool transaction) : IUndoTransaction
    {
        public void Commit() => owner.Close(frame, commit: true);
        public void Rollback() => owner.Close(frame, commit: false);
        public void Dispose()
        {
            // Do not mask the original callback exception with a second rollback failure.
            // The faulted frame remains available until explicit Clear after model recovery.
            if (!owner.IsFaulted) owner.Close(frame, commit: !transaction);
        }
    }

    private sealed class GroupChange(string label, IReadOnlyList<IUndoChange> changes) : IUndoChange
    {
        public string Label { get; } = label;
        public IReadOnlyList<IUndoChange> Changes { get; } = changes;
        public bool AffectsContent => Changes.Any(change => change.AffectsContent);
        public void Undo()
        {
            for (int i = Changes.Count - 1; i >= 0; i--) Changes[i].Undo();
        }
        public void Redo()
        {
            foreach (IUndoChange change in Changes) change.Redo();
        }
    }
}
