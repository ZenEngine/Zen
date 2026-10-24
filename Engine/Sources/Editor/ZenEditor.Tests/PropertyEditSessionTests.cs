using ZenEditor.Core.Assets;
using ZenEditor.DetailPanel;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Mock;
using ZenEditor.UndoRedo;
using Xunit;

namespace ZenEditor.Tests;

public sealed class PropertyEditSessionTests
{
    private static IValueSlot Slot(StructValue target, string name = "value") => new PropertyValueSlot(
        () => target.Field(name), value => target.Fields[name] = value);

    private static StructValue Target(double value)
    {
        var target = new StructValue();
        target.Fields["value"] = new ScalarValue(value);
        return target;
    }

    private static double Read(StructValue target) => ((ScalarValue)target.Fields["value"]).AsDouble();

    [Fact]
    public void MultiTargetEdit_ClonesInputAndRestoresIndividualValues()
    {
        var first = Target(1);
        var second = Target(2);
        var history = new UndoRedoHistory();
        using var edit = new PropertyEditSession(new[] { Slot(first), Slot(second) }, history);
        var value = new ScalarValue(9.0);

        edit.Set(value);
        value.Boxed = 100.0;
        Assert.Equal(9, Read(first));
        Assert.Equal(9, Read(second));
        Assert.NotSame(first.Fields["value"], second.Fields["value"]);
        edit.Set(new ScalarValue(9.0));
        Assert.Single(history.History);

        history.Undo();
        Assert.Equal(1, Read(first));
        Assert.Equal(2, Read(second));
        history.Redo();
        Assert.Equal(9, Read(first));
        Assert.Equal(9, Read(second));
    }

    [Fact]
    public void ThousandLiveUpdates_CoalesceAndNotifyEveryPreview()
    {
        var target = Target(0);
        var history = new UndoRedoHistory();
        var origins = new List<UndoOrigin>();
        using var edit = new PropertyEditSession(new[] { Slot(target) }, history, changed: origins.Add);

        edit.BeginLiveEdit();
        for (int value = 1; value <= 1000; value++)
        {
            edit.Set(new ScalarValue((double)value));
        }
        Assert.Equal(1000, Read(target));
        Assert.Equal(1000, origins.Count);
        edit.EndLiveEdit();

        Assert.Single(history.History);
        Assert.Equal(1, history.History[0].ChangeCount);
        history.Undo();
        Assert.Equal(0, Read(target));
        Assert.Equal(UndoOrigin.Undo, origins[^1]);
        history.Redo();
        Assert.Equal(1000, Read(target));
        Assert.Equal(UndoOrigin.Redo, origins[^1]);
    }

    [Fact]
    public void CancelLiveEdit_RestoresValueDirtyAndExistingRedo()
    {
        var target = Target(0);
        var history = new UndoRedoHistory();
        UndoOrigin? lastOrigin = null;
        using var edit = new PropertyEditSession(new[] { Slot(target) }, history,
            changed: origin => lastOrigin = origin);
        edit.Set(new ScalarValue(1.0));
        history.Undo();
        Assert.False(history.IsDirty);

        edit.BeginLiveEdit();
        edit.Set(new ScalarValue(10.0));
        edit.Set(new ScalarValue(20.0));
        edit.CancelLiveEdit();

        Assert.False(edit.IsLiveEditing);
        Assert.Equal(0, Read(target));
        Assert.False(history.IsDirty);
        Assert.True(history.CanRedo);
        Assert.Equal(UndoOrigin.Rollback, lastOrigin);
        history.Redo();
        Assert.Equal(1, Read(target));
    }

    [Fact]
    public void LiveEditReturningToStart_CommitsNoEntryAndPreservesRedo()
    {
        var target = Target(0);
        var history = new UndoRedoHistory();
        using var edit = new PropertyEditSession(new[] { Slot(target) }, history);
        edit.Set(new ScalarValue(1.0));
        history.Undo();

        edit.BeginLiveEdit();
        edit.Set(new ScalarValue(2.0));
        edit.Set(new ScalarValue(0.0));
        edit.EndLiveEdit();

        Assert.Single(history.History);
        Assert.False(history.CanUndo);
        Assert.True(history.CanRedo);
        Assert.False(history.IsDirty);
        history.Redo();
        Assert.Equal(1, Read(target));
    }

    [Fact]
    public void NotificationFailure_DoesNotLoseRecordedOrReplayedChange()
    {
        var target = Target(0);
        var history = new UndoRedoHistory();
        using var edit = new PropertyEditSession(new[] { Slot(target) }, history, changed: _ =>
        {
            Assert.Single(history.History);
            throw new InvalidOperationException("observer failed");
        });

        edit.Set(new ScalarValue(5.0));
        Assert.True(history.CanUndo);
        Assert.False(history.IsFaulted);
        Assert.NotEmpty(history.ObserverErrors);
        history.Undo();
        Assert.Equal(0, Read(target));
        Assert.True(history.CanRedo);
        Assert.False(history.IsFaulted);
        history.Redo();
        Assert.Equal(5, Read(target));
    }

    [Fact]
    public void MultiTargetSetterFailure_RestoresEarlierTargets()
    {
        var first = Target(1);
        var second = Target(2);
        IValueSlot rejected = new PropertyValueSlot(() => second.Field("value"), value =>
        {
            if (((ScalarValue)value).AsDouble() == 9)
            {
                throw new InvalidOperationException("rejected");
            }
            second.Fields["value"] = value;
        });
        var history = new UndoRedoHistory();
        using var edit = new PropertyEditSession(new[] { Slot(first), rejected }, history);

        Assert.Throws<InvalidOperationException>(() => edit.Set(new ScalarValue(9.0)));

        Assert.Equal(1, Read(first));
        Assert.Equal(2, Read(second));
        Assert.Empty(history.History);
    }

    [Fact]
    public void DisposeAfterSetterFailure_PreservesOriginalException()
    {
        var target = Target(1);
        var failure = new InvalidOperationException("setter rejected the value");
        IValueSlot slot = new PropertyValueSlot(() => target.Field("value"), value =>
        {
            if (((ScalarValue)value).AsDouble() == 9)
            {
                throw failure;
            }
            target.Fields["value"] = value;
        });
        var history = new UndoRedoHistory();

        Exception thrown = Assert.Throws<InvalidOperationException>(() =>
        {
            using var edit = new PropertyEditSession(new[] { slot }, history);
            edit.BeginLiveEdit();
            edit.Set(new ScalarValue(9.0));
        });

        Assert.Same(failure, thrown);
        Assert.Equal(1, Read(target));
        Assert.True(history.IsFaulted);
    }

    [Fact]
    public void MissingValueInTrackedEdit_IsRejectedBeforeAnyTargetChanges()
    {
        var first = Target(1);
        var missing = new StructValue();
        var history = new UndoRedoHistory();
        using var edit = new PropertyEditSession(new[] { Slot(first), Slot(missing) }, history);

        Assert.Throws<InvalidOperationException>(() => edit.Set(new ScalarValue(9.0)));

        Assert.Equal(1, Read(first));
        Assert.Null(missing.Field("value"));
        Assert.Empty(history.History);
        Assert.False(history.IsFaulted);
    }

    [Fact]
    public void ExternalMutation_BreaksAdjacentPropertyCoalescing()
    {
        var target = Target(0);
        var history = new UndoRedoHistory();
        using var edit = new PropertyEditSession(new[] { Slot(target) }, history);
        edit.BeginLiveEdit();
        edit.Set(new ScalarValue(1.0));
        target.Fields["value"] = new ScalarValue(5.0);
        edit.Set(new ScalarValue(2.0));
        edit.EndLiveEdit();

        Assert.Single(history.History);
        Assert.Equal(2, history.History[0].ChangeCount);
    }

    [Fact]
    public void CancelWithoutHistory_RestoresDeepSnapshot()
    {
        var target = Target(1);
        using var edit = new PropertyEditSession(new[] { Slot(target) });
        edit.BeginLiveEdit();
        edit.Set(new ScalarValue(2.0));
        edit.CancelLiveEdit();
        Assert.Equal(1, Read(target));
        Assert.False(edit.IsLiveEditing);
    }

    [Fact]
    public void PropertyHandle_ReplayRefreshesEvenWhenAnotherObserverFails()
    {
        var target = Target(1);
        var history = new UndoRedoHistory();
        int refreshed = 0;
        int notified = 0;
        var handle = new PropertyHandle(MockSchemaProvider.Build(),
            new Property { Name = "value", Type = ZnTypeRef.Double }, new[] { Slot(target) }, history,
            refresh: () => refreshed++);
        handle.Changed += () => throw new InvalidOperationException("observer failed");
        handle.Changed += () => notified++;

        handle.SetDouble(2);
        Assert.Equal(1, notified);
        Assert.Equal(0, refreshed);
        history.Undo();
        Assert.Equal(1, Read(target));
        Assert.Equal(2, notified);
        Assert.Equal(1, refreshed);
        Assert.False(history.IsFaulted);
    }

    [Fact]
    public void NestedPropertyEdit_NotifiesEveryAncestor()
    {
        var target = Target(1);
        var history = new UndoRedoHistory();
        TypeRegistry registry = MockSchemaProvider.Build();
        var field = new Property { Name = "value", Type = ZnTypeRef.Double };
        var root = new PropertyHandle(registry, field, new[] { Slot(target) }, history);
        var middle = new PropertyHandle(registry, field, new[] { Slot(target) }, history, parent: root);
        var leaf = new PropertyHandle(registry, field, new[] { Slot(target) }, history, parent: middle);
        int rootNotifications = 0;
        root.Changed += () => rootNotifications++;

        leaf.SetDouble(9);
        history.Undo();

        Assert.Equal(2, rootNotifications);
        Assert.Equal(1, Read(target));
    }

    [Fact]
    public void ArrayStructureEdit_UndoThenOlderElementEdit_ResolvesCurrentArray()
    {
        TypeRegistry registry = MockSchemaProvider.Build();
        var target = new StructValue();
        var array = new ArrayValue();
        array.Items.Add(new ScalarValue("original"));
        target.Fields["ComponentTags"] = array;
        var history = new UndoRedoHistory();
        var tags = new PropertyHandle(registry, new Property
        {
            Name = "ComponentTags",
            Type = new ZnTypeRef { Kind = TypeKind.Array, Element = ZnTypeRef.String },
        }, new[] { Slot(target, "ComponentTags") }, history);

        tags.Children().Single().SetString("edited");
        var expanded = (ArrayValue)tags.AsArray()!.Clone();
        expanded.Items.Add(new ScalarValue(string.Empty));
        tags.Set(expanded);
        Assert.Equal(2, ((ArrayValue)target.Fields["ComponentTags"]).Items.Count);
        Assert.Equal(2, history.History.Count);

        history.Undo();
        ArrayValue current = (ArrayValue)target.Fields["ComponentTags"];
        Assert.Single(current.Items);
        Assert.Equal("edited", ((ScalarValue)current.Items[0]).AsString());
        history.Undo();
        current = (ArrayValue)target.Fields["ComponentTags"];
        Assert.Equal("original", ((ScalarValue)current.Items[0]).AsString());
        history.Redo();
        history.Redo();
        current = (ArrayValue)target.Fields["ComponentTags"];
        Assert.Equal(2, current.Items.Count);
        Assert.Equal("edited", ((ScalarValue)current.Items[0]).AsString());
    }

    [Fact]
    public void DeleteUndo_ThenPropertyUndo_RestoresReattachedEntity()
    {
        var history = new UndoRedoHistory();
        var entity = new Entity("original");
        var document = new EntityDocument(new LevelAsset(), history);
        entity.Id = document.AllocateEntityId();
        document.ApplyLocalChange(new CreateEntity(entity, EntityId.None, 0));
        history.Clear();
        var slot = new PropertyValueSlot(() => new ScalarValue(entity.Name),
            value => entity.Name = ((ScalarValue)value).AsString());
        using var edit = new PropertyEditSession(new[] { slot }, history);

        edit.Set(new ScalarValue("edited"));
        document.ApplyLocalChange(new DeleteEntity(entity.Id));
        history.Undo();
        Assert.Same(entity, document.Asset.Entities.Single());
        history.Undo();
        Assert.Equal("original", document.Asset.Entities.Single().Name);
    }
}
