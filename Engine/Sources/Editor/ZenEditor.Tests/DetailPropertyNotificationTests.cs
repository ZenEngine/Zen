using Avalonia.Controls;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.DetailPanel;
using ZenEditor.DetailPanel.ViewModels;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Entities;
using ZenEditor.UndoRedo;
using Xunit;

namespace ZenEditor.Tests;

public sealed class DetailPropertyNotificationTests
{
    private sealed class NullEditors : IPropertyEditorRegistry
    {
        public Control? Create(PropertyHandle handle) => null;
    }

    private static (TypeRegistry registry, EntityDocument document, Entity first, Entity second,
        UndoRedoHistory history, SelectionService selection) Setup()
    {
        // A scalar-only schema keeps these notification tests independent from control construction.
        var cls = new ZnClass
        {
            Id = new TypeId("TestComponent"),
            Name = "TestComponent",
            Fields = new[] { new Property { Name = "Value", Type = ZnTypeRef.Double } },
        };
        var registry = new TypeRegistry("test", new[] { cls });
        var first = MakeEntity(cls, "A", 1);
        var second = MakeEntity(cls, "B", 2);
        var asset = new LevelAsset();
        asset.Entities.Add(first);
        asset.Entities.Add(second);
        var history = new UndoRedoHistory();
        var document = new EntityDocument(asset, history);
        return (registry, document, first, second, history, new SelectionService());
    }

    private static Entity MakeEntity(ZnClass cls, string name, double value)
    {
        var entity = new Entity(name);
        var values = new StructValue();
        values.Fields["Value"] = new ScalarValue(value);
        entity.AddComponent(new ComponentInstance(cls, values));
        return entity;
    }

    private static PropertyHandle Handle(DetailPanelViewModel vm) =>
        vm.Rows.Single(row => row.Handle?.Desc.Name == "Value").Handle!;

    private static double Read(Entity entity) =>
        ((ScalarValue)entity.Components[0].Values.Fields["Value"]).AsDouble();

    [Fact]
    public void UndoAfterSelectionMoves_ReportsOriginalDocumentAndEntity()
    {
        var (registry, document, first, second, history, selection) = Setup();
        using var vm = new DetailPanelViewModel(history, registry, selection,
            editors: new NullEditors(), document: document);
        var notifications = new List<(EntityDocument Document, EntityId[] Targets)>();
        vm.EntityValuesChanged += (doc, ids) => notifications.Add((doc, ids.ToArray()));
        selection.SetSelection(new[] { first });
        Handle(vm).SetDouble(9);
        selection.SetSelection(new[] { second }); // Programmatic selection is not in this history.
        notifications.Clear();

        history.Undo();

        Assert.Equal(1, Read(first));
        Assert.Equal(2, Read(second));
        var notification = Assert.Single(notifications);
        Assert.Same(document, notification.Document);
        Assert.Equal(new[] { first.Id }, notification.Targets);
        Assert.DoesNotContain(second.Id, notification.Targets);
        Assert.Same(second, Assert.Single(selection.Selection));
    }

    [Fact]
    public void MultiTargetUndo_ReportsAllOriginalTargetsAfterSelectionClears()
    {
        var (registry, document, first, second, history, selection) = Setup();
        using var vm = new DetailPanelViewModel(history, registry, selection,
            editors: new NullEditors(), document: document);
        selection.SetSelection(new[] { first, second });
        Handle(vm).SetDouble(9);
        selection.Clear();
        IReadOnlyList<EntityId>? notified = null;
        vm.EntityValuesChanged += (_, ids) => notified = ids;

        history.Undo();

        Assert.Equal(1, Read(first));
        Assert.Equal(2, Read(second));
        Assert.Equal(new[] { first.Id, second.Id }, notified);
    }

    [Fact]
    public void ObserverFailures_DoNotBlockOtherEntityOrLegacyObservers()
    {
        var (registry, document, first, _, history, selection) = Setup();
        using var vm = new DetailPanelViewModel(history, registry, selection,
            editors: new NullEditors(), document: document);
        selection.SetSelection(new[] { first });
        int entityNotifications = 0;
        int legacyNotifications = 0;
        vm.EntityValuesChanged += (_, _) => throw new InvalidOperationException("entity observer failed");
        vm.EntityValuesChanged += (_, _) => entityNotifications++;
        vm.ValueChanged += () => throw new InvalidOperationException("legacy observer failed");
        vm.ValueChanged += () => legacyNotifications++;

        Handle(vm).SetDouble(9);
        history.Undo();

        Assert.Equal(2, entityNotifications);
        Assert.Equal(2, legacyNotifications);
        Assert.Equal(1, Read(first));
        Assert.False(history.IsFaulted);
        Assert.True(history.CanRedo);
    }

    [Fact]
    public void EditingAValue_MarksTheDocumentDirty_AndNotifiesValuesEdited_WithoutHostWiring()
    {
        // 未保存マークと「この個体の値が編集された」通知はパネル自身が document へ伝える。
        // 外側の Contribution に任せると、窓ローカルのパネル(Prefab エディタ)で結線漏れが起きる。
        var (registry, document, first, _, history, selection) = Setup();
        using var vm = new DetailPanelViewModel(history, registry, selection,
            editors: new NullEditors(), document: document);
        selection.SetSelection(new[] { first });
        document.ClearDirty();
        var edited = new List<EntityId[]>();
        document.ValuesEdited += ids => edited.Add(ids.ToArray());

        Handle(vm).SetDouble(9);

        Assert.True(document.IsDirty);
        Assert.Equal(new[] { first.Id }, Assert.Single(edited));
    }

    [Fact]
    public void ForeignEntityWithSameId_DoesNotReportActiveDocumentTargets()
    {
        var (registry, document, first, _, history, selection) = Setup();
        Entity foreign = MakeEntity(first.Components[0].Type, "other document", 3);
        foreign.Id = first.Id;
        using var vm = new DetailPanelViewModel(history, registry, selection,
            editors: new NullEditors(), document: document);
        selection.SetSelection(new[] { foreign });
        int entityNotifications = 0;
        int legacyNotifications = 0;
        vm.EntityValuesChanged += (_, _) => entityNotifications++;
        vm.ValueChanged += () => legacyNotifications++;

        Handle(vm).SetDouble(9);

        Assert.Equal(0, entityNotifications);
        Assert.Equal(1, legacyNotifications);
        Assert.Equal(1, Read(first));
        Assert.Equal(9, Read(foreign));
    }
}
