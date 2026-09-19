using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.Reflection.Entities;
using ZenEditor.UndoRedo;
using Xunit;

namespace ZenEditor.Tests;

public sealed class SceneUndoIntegrationTests
{
    [Fact]
    public void SceneObservers_SeeRecordedEditAndRestoredCursor_AndCannotLoseHistory()
    {
        var history = new UndoRedoHistory();
        var document = new EntityDocument(new LevelAsset(), history);
        EntityId id = document.AllocateEntityId();
        var observed = new List<(int Cursor, bool Exists, bool Inverted)>();
        document.Changed += _ => throw new InvalidOperationException("Broken panel");
        document.Changed += batch => observed.Add((history.AppliedCount,
            document.Index.TryGetEntity(id, out _), batch.Inverted));

        document.ApplyLocalChange(new CreateEntity(id, EntityId.None, 0, "Entity"));
        history.Undo();
        history.Redo();

        Assert.Equal(new[] { (1, true, false), (0, false, true), (1, true, false) }, observed);
        Assert.False(history.IsFaulted);
        Assert.Equal(3, history.ObserverErrors.Count);
        Assert.Single(history.History);
    }

    [Fact]
    public void UndoAndRedo_AfterSave_MarkTheSceneUnsaved()
    {
        var history = new UndoRedoHistory();
        var document = new EntityDocument(new LevelAsset(), history);
        document.ApplyLocalChange(new CreateEntity(document.AllocateEntityId(), EntityId.None, 0, "Entity"));
        document.ClearDirty();

        history.Undo();
        Assert.True(document.IsDirty);
        document.ClearDirty();
        history.Redo();
        Assert.True(document.IsDirty);
    }

    [Fact]
    public void SceneBatch_RetainsItsChangesIfTheCallerReusesTheList()
    {
        var history = new UndoRedoHistory();
        var document = new EntityDocument(new LevelAsset(), history);
        EntityId a = document.AllocateEntityId();
        EntityId b = document.AllocateEntityId();
        var changes = new List<ISceneChange>
        {
            new CreateEntity(a, EntityId.None, 0, "A"),
            new CreateEntity(b, EntityId.None, 1, "B")
        };
        int notifications = 0;
        document.Changed += _ => notifications++;
        document.ApplyLocalChanges(changes, "Create pair");
        changes.Clear();

        Assert.Equal(1, notifications);
        history.Undo();
        Assert.Empty(document.Asset.Entities);
        history.Redo();
        Assert.Equal(new[] { a, b }, document.Asset.Entities.Select(entity => entity.Id));
        Assert.Equal(3, notifications);
        Assert.Single(history.History);
    }

    [Fact]
    public void UncommittedSceneTransaction_RestoresTreeAndKeepsRedo()
    {
        var history = new UndoRedoHistory();
        var document = new EntityDocument(new LevelAsset(), history);
        EntityId first = document.AllocateEntityId();
        document.ApplyLocalChange(new CreateEntity(first, EntityId.None, 0, "First"));
        history.Undo();

        using (history.BeginTransaction("Cancelled create"))
        {
            document.ApplyLocalChange(new CreateEntity(document.AllocateEntityId(), EntityId.None, 0, "Temporary"));
        }

        Assert.Empty(document.Asset.Entities);
        Assert.True(history.CanRedo);
        history.Redo();
        Assert.Equal(first, Assert.Single(document.Asset.Entities).Id);
    }

    [Fact]
    public void Selection_RecordsBeforeNotifying_AndDoesNotChangeSavedContent()
    {
        var history = new UndoRedoHistory();
        var selection = new SelectionService(history);
        var cursors = new List<int>();
        selection.Changed += _ => throw new InvalidOperationException("Broken inspector");
        selection.Changed += _ => cursors.Add(history.AppliedCount);

        selection.SetSelection(new[] { new object() });
        history.Undo();
        history.Redo();

        Assert.Equal(new[] { 1, 0, 1 }, cursors);
        Assert.False(history.IsDirty);
        Assert.False(history.IsFaulted);
        Assert.False(Assert.Single(history.History).AffectsContent);
        Assert.Equal(3, history.ObserverErrors.Count);
    }
}
