using Xunit;

namespace ZenEditor.UndoRedo.Tests;

public sealed class HistoryTests
{
    [Fact]
    public void LabelsAndJumpFollowChronologicalHistory()
    {
        var history = new UndoRedoHistory();
        var value = new Value();
        Set(history, value, 1, "first");
        Set(history, value, 2, "second");
        Set(history, value, 3, "third");
        history.JumpTo(1);
        Assert.Equal(1, value.Current);
        Assert.Equal(1, history.AppliedCount);
        Assert.Equal(new[] { "first", "second", "third" }, history.History.Select(entry => entry.Label));
        history.JumpTo(99);
        Assert.Equal(3, value.Current);
        history.JumpTo(-1);
        Assert.Equal(0, value.Current);
        Assert.False(history.CanUndo);
        Assert.True(history.CanRedo);
    }

    [Fact]
    public void ThousandDragUpdatesBecomeOneChange()
    {
        var history = new UndoRedoHistory();
        var value = new Value();
        using (history.BeginCoalescingScope("drag"))
            for (int i = 1; i <= 1000; i++) Set(history, value, i);
        Assert.Equal(1, Assert.Single(history.History).ChangeCount);
        history.Undo();
        Assert.Equal(0, value.Current);
        history.Redo();
        Assert.Equal(1000, value.Current);
    }

    [Fact]
    public void PropertyMergeRequiresContiguousSnapshots()
    {
        var target = new Value();
        var previous = new PropertyUndoChange<int>("value", target, "value", 0, 1, value => target.Current = value);
        var afterExternalEdit = new PropertyUndoChange<int>("value", target, "value", 50, 100, value => target.Current = value);
        Assert.False(previous.TryMerge(afterExternalEdit, out _));
        var history = new UndoRedoHistory();
        using (history.BeginCoalescingScope("drag"))
        {
            history.Execute(previous);
            target.Current = 50;
            history.Execute(afterExternalEdit);
        }
        Assert.Equal(2, Assert.Single(history.History).ChangeCount);
    }

    [Fact]
    public void SharedStructuralComparerAllowsDetachedSnapshotsToMerge()
    {
        var history = new UndoRedoHistory();
        var target = new object();
        var comparer = new IntArrayComparer();
        int[] value = [0];
        using (history.BeginCoalescingScope("array drag"))
        {
            history.Execute(new PropertyUndoChange<int[]>("array", target, "items", value, [1],
                next => value = next, snapshot: source => source.ToArray(), comparer: comparer));
            history.Execute(new PropertyUndoChange<int[]>("array", target, "items", value, [2],
                next => value = next, snapshot: source => source.ToArray(), comparer: comparer));
        }
        Assert.Equal(1, Assert.Single(history.History).ChangeCount);
        history.Undo();
        Assert.Equal(0, value[0]);
        history.Redo();
        Assert.Equal(2, value[0]);
    }

    [Fact]
    public void CancelPreservesSavedStateAndRedoBranch()
    {
        var history = new UndoRedoHistory();
        var value = new Value();
        Set(history, value, 10);
        history.Undo();
        using (history.BeginTransaction("cancel drag", coalesce: true))
        {
            Set(history, value, 20);
            Set(history, value, 30);
            Assert.True(history.IsDirty);
        }
        Assert.Equal(0, value.Current);
        Assert.False(history.IsDirty);
        Assert.True(history.CanRedo);
        history.Redo();
        Assert.Equal(10, value.Current);
    }

    [Fact]
    public void NetZeroCoalescedEditPreservesRedo()
    {
        var history = new UndoRedoHistory();
        var value = new Value();
        Set(history, value, 10);
        history.Undo();
        using (history.BeginCoalescingScope("unchanged"))
        {
            Set(history, value, 20);
            Set(history, value, 0);
        }
        Assert.False(history.IsDirty);
        Assert.Equal(0, history.AppliedCount);
        Assert.True(history.CanRedo);
        Assert.Single(history.History);
    }

    [Fact]
    public void NestedTransactionCanCancelInsideCoalescingAndBatchScopes()
    {
        var history = new UndoRedoHistory();
        var value = new Value();
        using (history.BeginCoalescingScope("outer"))
        {
            Set(history, value, 1);
            using (history.BeginTransaction("cancel child"))
            {
                using (history.BeginScope("nested batch")) Set(history, value, 2);
                Set(history, value, 3);
            }
            Assert.Equal(1, value.Current);
            using (var child = history.BeginTransaction("commit child", coalesce: true))
            {
                Set(history, value, 4);
                Set(history, value, 5);
                child.Commit();
            }
            Set(history, value, 6);
        }
        Assert.Equal(3, Assert.Single(history.History).ChangeCount);
        history.Undo();
        Assert.Equal(0, value.Current);
        history.Redo();
        Assert.Equal(6, value.Current);
    }

    [Fact]
    public void CommittedChildIsUndoneByOuterRollback()
    {
        var history = new UndoRedoHistory();
        var value = new Value();
        using (history.BeginTransaction("outer"))
        {
            Set(history, value, 1);
            using var child = history.BeginTransaction("child");
            Set(history, value, 2);
            child.Commit();
        }
        Assert.Equal(0, value.Current);
        Assert.Empty(history.History);
        Assert.False(history.IsDirty);
    }

    [Fact]
    public void BatchScopeAutoCommitsOnExceptionalExit()
    {
        var history = new UndoRedoHistory();
        var value = new Value();
        Assert.Throws<InvalidOperationException>((Action)(() =>
        {
            using var scope = history.BeginScope("batch");
            Set(history, value, 1);
            throw new InvalidOperationException("caller failure");
        }));
        Assert.Single(history.History);
        history.Undo();
        Assert.Equal(0, value.Current);
    }

    [Fact]
    public void ScopesRequireLifoAndDuplicateDisposeCannotCloseParent()
    {
        var history = new UndoRedoHistory();
        var value = new Value();
        IDisposable outer = history.BeginScope("outer");
        IDisposable child = history.BeginScope("child");
        Assert.Throws<InvalidOperationException>(outer.Dispose);
        Set(history, value, 1);
        child.Dispose();
        child.Dispose();
        Assert.False(history.CanUndo);
        Set(history, value, 2);
        outer.Dispose();
        Assert.Single(history.History);
        history.Undo();
        Assert.Equal(0, value.Current);
    }

    [Fact]
    public void NonContentSelectionDoesNotChangeSavedRevision()
    {
        var history = new UndoRedoHistory();
        var content = new Value();
        var selection = new Value();
        Set(history, content, 1);
        history.MarkSaved(history.CaptureSavePoint());
        Set(history, selection, 2, affectsContent: false);
        Assert.False(history.IsDirty);
        history.Undo();
        Assert.Equal(0, selection.Current);
        Assert.False(history.IsDirty);
        history.Undo();
        Assert.True(history.IsDirty);
        history.Redo();
        Assert.False(history.IsDirty);
    }

    [Fact]
    public void NewBranchAtSameCursorIsDirty()
    {
        var history = new UndoRedoHistory();
        var value = new Value();
        Set(history, value, 1);
        history.MarkSaved(history.CaptureSavePoint());
        history.Undo();
        Set(history, value, 2);
        Assert.Equal(1, history.AppliedCount);
        Assert.True(history.IsDirty);
        Assert.False(history.CanRedo);
    }

    [Fact]
    public void SaveCompletionUsesCapturedRevision()
    {
        var history = new UndoRedoHistory();
        var value = new Value();
        Set(history, value, 1);
        SavePoint saving = history.CaptureSavePoint();
        Set(history, value, 2);
        history.MarkSaved(saving);
        Assert.True(history.IsDirty);
        history.Undo();
        Assert.False(history.IsDirty);
    }

    [Fact]
    public void SaveTokensCannotCrossDocumentBoundaries()
    {
        var first = new UndoRedoHistory();
        var second = new UndoRedoHistory();
        Assert.Throws<ArgumentException>(() => second.MarkSaved(first.CaptureSavePoint()));
        Assert.Throws<ArgumentException>(() => first.MarkSaved(default));
    }

    [Fact]
    public void ClearInvalidatesPendingSaveTokensFromPreviousModelLifetime()
    {
        var history = new UndoRedoHistory();
        SavePoint previous = history.CaptureSavePoint();
        history.Clear();
        Assert.Throws<ArgumentException>(() => history.MarkSaved(previous));
        Assert.False(history.IsDirty);
    }

    [Fact]
    public void MutableSnapshotsRemainDetachedFromLiveModel()
    {
        var history = new UndoRedoHistory();
        var target = new object();
        int[] before = [1];
        int[] after = [2];
        int[] current = before;
        var change = new PropertyUndoChange<int[]>("array", target, "items", before, after,
            value => current = value, value => value.ToArray());
        before[0] = 90;
        after[0] = 91;
        history.Execute(change);
        Assert.Equal(2, current[0]);
        current[0] = 92;
        history.Undo();
        Assert.Equal(1, current[0]);
        current[0] = 93;
        history.Redo();
        Assert.Equal(2, current[0]);
    }

    [Fact]
    public void PropertyReplayCanResolveRecreatedEntityByStableId()
    {
        var history = new UndoRedoHistory();
        var entities = new Dictionary<int, Value> { [7] = new() };
        history.Execute(new PropertyUndoChange<int>("value", entities, (7, "value"), 0, 10,
            value => entities[7].Current = value));
        Value original = entities[7];
        history.Execute(new DelegateUndoChange("delete", () => entities[7] = new Value { Current = 10 },
            () => entities.Remove(7)));
        history.Undo();
        Assert.NotSame(original, entities[7]);
        history.Undo();
        Assert.Equal(0, entities[7].Current);
        history.Redo();
        Assert.Equal(10, entities[7].Current);
    }

    [Fact]
    public void ManualBatchAndTransactionComposeAndReplaySuppressesLegacyPush()
    {
        var history = new UndoRedoHistory();
        int value = 0;
        void Apply(int next)
        {
            int previous = value;
            value = next;
            history.Push("value", () => Apply(previous), () => Apply(next));
        }
        history.BeginBatch("outer");
        Apply(1);
        using (var transaction = history.BeginTransaction("child"))
        {
            Apply(2);
            transaction.Commit();
        }
        history.EndBatch();
        history.Undo();
        Assert.Equal(0, value);
        history.Redo();
        Assert.Equal(2, value);
        Assert.Single(history.History);
    }

    private static void Set(UndoRedoHistory history, Value target, int next, string label = "value", bool affectsContent = true)
        => history.Execute(new PropertyUndoChange<int>(label, target, "value", target.Current, next,
            value => target.Current = value, affectsContent: affectsContent));

    private sealed class Value { public int Current { get; set; } }

    private sealed class IntArrayComparer : IEqualityComparer<int[]>
    {
        public bool Equals(int[]? x, int[]? y) => x is not null && y is not null && x.SequenceEqual(y);
        public int GetHashCode(int[] obj) => obj.Aggregate(0, HashCode.Combine);
    }
}
