using Xunit;

namespace ZenEditor.UndoRedo.Tests;

public sealed class NotificationAndFailureTests
{
    [Fact]
    public void ChangedUpdatesCommandAvailabilityAndLiveDirtyState()
    {
        var history = new UndoRedoHistory();
        var states = new List<(bool Undo, bool Redo, bool Dirty)>();
        history.Push("existing", () => { }, () => { });
        history.MarkSaved(history.CaptureSavePoint());
        history.Changed += () => states.Add((history.CanUndo, history.CanRedo, history.IsDirty));
        using (history.BeginTransaction("cancel"))
        {
            Assert.Equal((false, false, false), states[^1]);
            history.Push("temporary", () => { }, () => { });
            Assert.Equal((false, false, true), states[^1]);
        }
        Assert.Equal((true, false, false), states[^1]);
        using (history.BeginScope("empty")) Assert.Equal((false, false, false), states[^1]);
        Assert.Equal((true, false, false), states[^1]);
    }

    [Fact]
    public void ObserversSeeRecordedEditAndFailuresDoNotDiscardIt()
    {
        var history = new UndoRedoHistory();
        int value = 0;
        bool secondObserverCalled = false;
        int failureReports = 0;
        history.Completed += args =>
        {
            Assert.Equal(UndoOrigin.Edit, args.Origin);
            Assert.Equal(1, value);
            Assert.Equal(1, history.AppliedCount);
            throw new InvalidOperationException("observer");
        };
        history.Completed += _ => secondObserverCalled = true;
        history.ObserverFailed += _ => failureReports++;
        history.Execute(new DelegateUndoChange("edit", () => value = 0, () => value = 1));
        Assert.True(secondObserverCalled);
        Assert.Equal(1, failureReports);
        Assert.Single(history.ObserverErrors);
        Assert.False(history.IsFaulted);
        Assert.True(history.CanUndo);
    }

    [Fact]
    public void SynchronousReentrantEditIsRejectedAsObserverFailure()
    {
        var history = new UndoRedoHistory();
        int value = 0;
        history.Changed += () => history.Execute(new DelegateUndoChange("reentrant", () => value = 0, () => value = 2));
        history.Execute(new DelegateUndoChange("first", () => value = 0, () => value = 1));
        Assert.Equal(1, value);
        Assert.Single(history.History);
        Assert.IsType<InvalidOperationException>(Assert.Single(history.ObserverErrors));
        Assert.False(history.IsFaulted);
    }

    [Fact]
    public void ScopeClosedFromNotificationIsDeferredInsteadOfLeakingAndDisablingUndo()
    {
        // A panel rebuilt by an observer tears down the focused editor, which ends its gesture
        // inside the notification. The frame must still close, or Undo stays dead for the session.
        var history = new UndoRedoHistory();
        int value = 0;
        IUndoTransaction? gesture = history.BeginTransaction("gesture", coalesce: true);
        history.Changed += () =>
        {
            gesture?.Commit();
            gesture = null;
        };
        history.Completed += _ =>
        {
            gesture?.Commit();
            gesture = null;
        };

        history.Execute(new NotifyingChange("delete", () => value = 0, () => value = 1, _ =>
        {
            gesture?.Commit();
            gesture = null;
        }));

        Assert.Empty(history.ObserverErrors);
        Assert.True(history.CanUndo);
        Assert.Single(history.History);
        history.Undo();
        Assert.Equal(0, value);

        // Later edits are ordinary entries again rather than being swallowed by a leaked frame.
        history.Execute(new DelegateUndoChange("next", () => value = 0, () => value = 5));
        Assert.True(history.CanUndo);
        history.Undo();
        Assert.Equal(0, value);
    }

    [Fact]
    public void ChangeNotificationsRunLiveAndAfterCompleteReplayInReverseOrder()
    {
        var history = new UndoRedoHistory();
        var notifications = new List<string>();
        int a = 0, b = 0;
        using (history.BeginScope("both"))
        {
            history.Execute(new NotifyingChange("a", () => a = 0, () => a = 1,
                origin => notifications.Add($"{origin}:a:{a},{b}:{history.AppliedCount}")));
            Assert.Single(notifications);
            history.Execute(new NotifyingChange("b", () => b = 0, () => b = 2,
                origin => notifications.Add($"{origin}:b:{a},{b}:{history.AppliedCount}")));
        }
        notifications.Clear();
        history.Undo();
        Assert.Equal(new[] { "Undo:b:0,0:0", "Undo:a:0,0:0" }, notifications);
        notifications.Clear();
        history.Redo();
        Assert.Equal(new[] { "Redo:a:1,2:1", "Redo:b:1,2:1" }, notifications);
    }

    [Fact]
    public void ChangeNotificationFailureLeavesRollbackAndReplayUsable()
    {
        var history = new UndoRedoHistory();
        int value = 0;
        using (history.BeginTransaction("cancel"))
            history.Execute(new NotifyingChange("value", () => value = 0, () => value = 1,
                _ => throw new InvalidOperationException("view failure")));
        Assert.Equal(0, value);
        Assert.Equal(2, history.ObserverErrors.Count);
        Assert.False(history.IsFaulted);
        Assert.Empty(history.History);
    }

    [Fact]
    public void CompletedReportsLeafMetadataForNestedTransactions()
    {
        var history = new UndoRedoHistory();
        var completed = new List<UndoCompletedEventArgs>();
        history.Completed += completed.Add;
        using (history.BeginScope("outer"))
        {
            history.Execute(new DelegateUndoChange("selection", () => { }, () => { }, affectsContent: false));
            using var child = history.BeginTransaction("child");
            history.Execute(new DelegateUndoChange("content", () => { }, () => { }));
            child.Commit();
        }
        UndoCompletedEventArgs entry = Assert.Single(completed);
        Assert.Equal("outer", entry.Label);
        Assert.True(entry.AffectsContent);
        Assert.Equal(new[] { "selection", "content" }, entry.Changes.Select(change => change.Label));
    }

    [Fact]
    public void CompletedChangesCannotBeUsedToReplaceAuthoritativeHistoryEntries()
    {
        var history = new UndoRedoHistory();
        int value = 0;
        history.Completed += args =>
        {
            var list = Assert.IsAssignableFrom<IList<IUndoChange>>(args.Changes);
            Assert.Throws<NotSupportedException>(() => list[0] = new DelegateUndoChange("replacement", () => value = 90, () => { }));
        };
        history.Execute(new DelegateUndoChange("original", () => value = 0, () => value = 1));
        history.Undo();
        Assert.Equal(0, value);
        Assert.Equal("original", Assert.Single(history.History).Label);
        Assert.Empty(history.ObserverErrors);
    }

    [Fact]
    public void FailingUndoRetainsHistoryAndFaultsRatherThanLosingEntry()
    {
        var history = new UndoRedoHistory();
        int value = 1;
        history.Push("partial failure", () => { value = 7; throw new InvalidOperationException("partial"); }, () => value = 1);
        Assert.Throws<InvalidOperationException>(history.Undo);
        Assert.Equal(7, value);
        Assert.True(history.IsFaulted);
        Assert.True(history.IsDirty);
        Assert.False(history.CanUndo);
        Assert.False(history.CanRedo);
        Assert.Equal(1, history.AppliedCount);
        Assert.Single(history.History);
        Assert.Throws<InvalidOperationException>(history.Redo);
        value = 0; // Caller repairs/reloads its model before acknowledging recovery.
        history.Clear();
        Assert.False(history.IsFaulted);
        Assert.False(history.IsDirty);
        Assert.Empty(history.History);
    }

    [Fact]
    public void FailingRedoRetainsRedoEntryAndCursor()
    {
        var history = new UndoRedoHistory();
        history.Push("failure", () => { }, () => throw new InvalidOperationException("redo"));
        history.Undo();
        Assert.Throws<InvalidOperationException>(history.Redo);
        Assert.True(history.IsFaulted);
        Assert.Equal(0, history.AppliedCount);
        Assert.Single(history.History);
    }

    [Fact]
    public void PartialCompositeFailureDoesNotPretendModelWasRestored()
    {
        var history = new UndoRedoHistory();
        int first = 1, second = 2;
        using (history.BeginScope("both"))
        {
            history.Push("first", () => throw new InvalidOperationException("first"), () => first = 1);
            history.Push("second", () => second = 0, () => second = 2);
        }
        Assert.Throws<InvalidOperationException>(history.Undo);
        Assert.Equal(1, first);
        Assert.Equal(0, second);
        Assert.True(history.IsFaulted);
        Assert.Equal(1, history.AppliedCount);
        Assert.Equal(2, Assert.Single(history.History).ChangeCount);
    }

    [Fact]
    public void FailedExecuteCannotMaskItsExceptionDuringTransactionDispose()
    {
        var history = new UndoRedoHistory();
        int value = 0;
        var original = new InvalidOperationException("partial mutation");
        Exception thrown = Assert.Throws<InvalidOperationException>(() =>
        {
            using var scope = history.BeginTransaction("failed edit");
            history.Execute(new DelegateUndoChange("failure", () => value = 0,
                () => { value = 1; throw original; }));
        });
        Assert.Same(original, thrown);
        Assert.Equal(1, value);
        Assert.True(history.IsFaulted);
        history.Clear();
        Assert.False(history.IsFaulted);
    }

    [Fact]
    public void ObserverFailureReportingCannotEscapeAndLoseHistory()
    {
        var history = new UndoRedoHistory();
        history.Changed += () => throw new InvalidOperationException("observer");
        history.ObserverFailed += _ => throw new InvalidOperationException("error handler");
        history.Push("edit", () => { }, () => { });
        Assert.Equal(2, history.ObserverErrors.Count);
        Assert.Single(history.History);
        Assert.False(history.IsFaulted);
    }

    [Fact]
    public void PersistentObserverFailuresRetainOnlyRecentDiagnostics()
    {
        var history = new UndoRedoHistory();
        int count = 0;
        history.Changed += () => throw new InvalidOperationException((++count).ToString());
        for (int i = 0; i < 100; i++) history.Push("edit", () => { }, () => { });
        Assert.Equal(UndoRedoHistory.ObserverErrorLimit, history.ObserverErrors.Count);
        Assert.Equal("37", history.ObserverErrors[0].Message);
        Assert.Equal("100", history.ObserverErrors[^1].Message);
        Assert.False(history.IsFaulted);
    }

    private sealed class NotifyingChange(string label, Action undo, Action redo, Action<UndoOrigin> notify)
        : IUndoChange, IUndoChangeNotification
    {
        public string Label { get; } = label;
        public bool AffectsContent => true;
        public void Undo() => undo();
        public void Redo() => redo();
        public void NotifyApplied(UndoOrigin origin) => notify(origin);
    }
}
