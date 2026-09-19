namespace ZenEditor.UndoRedo;

public sealed partial class UndoRedoHistory
{
    public const int ObserverErrorLimit = 64;
    private readonly List<Exception> _observerErrors = [];
    public IReadOnlyList<Exception> ObserverErrors => _observerErrors.AsReadOnly();
    public event Action? Changed;
    public event Action<UndoCompletedEventArgs>? Completed;
    public event Action<Exception>? ObserverFailed;

    private void PublishApplied(IReadOnlyList<IUndoChange> changes, UndoOrigin origin)
    {
        Notify(() =>
        {
            foreach (IUndoChange change in changes)
                if (change is IUndoChangeNotification notification)
                    InvokeObserver(() => notification.NotifyApplied(origin));
        });
    }

    private void PublishCompleted(UndoOrigin origin, string label, IReadOnlyList<IUndoChange> changes)
    {
        var args = new UndoCompletedEventArgs(origin, label, changes);
        Notify(() =>
        {
            if (Completed is { } completed)
                foreach (Action<UndoCompletedEventArgs> observer in completed.GetInvocationList())
                    InvokeObserver(() => observer(args));
            InvokeChanged();
        });
    }

    private void PublishChanged() => Notify(InvokeChanged);

    private void InvokeChanged()
    {
        if (Changed is { } changed)
            foreach (Action observer in changed.GetInvocationList()) InvokeObserver(observer);
    }

    private void Notify(Action action)
    {
        _notifying = true;
        try { action(); }
        finally { _notifying = false; }
    }

    private void InvokeObserver(Action observer)
    {
        try { observer(); }
        catch (Exception error)
        {
            RetainObserverError(error);
            if (ObserverFailed is { } failed)
            {
                foreach (Action<Exception> handler in failed.GetInvocationList())
                {
                    try { handler(error); }
                    catch (Exception reportingError) { RetainObserverError(reportingError); }
                }
            }
        }
    }

    private void RetainObserverError(Exception error)
    {
        if (_observerErrors.Count == ObserverErrorLimit) _observerErrors.RemoveAt(0);
        _observerErrors.Add(error);
    }
}
