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

/// <summary>
/// 詳細パネルの値編集が文書の編集入口(<see cref="EntityDocument.ApplyLocalChanges"/>)で確定することの検証
/// (Docs/Design/SceneEditModel.md §3)。Undo・dirty・変更通知がほかの編集と同じ 1 経路に乗る。
/// </summary>
[Collection("AvaloniaStatics")] // 配列の要素行が MenuItem を作る = Avalonia の静的なプロパティ登録表を触る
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
            Fields = new[]
            {
                new Property { Name = "Value", Type = ZnTypeRef.Double },
                new Property { Name = "Items", Type = ZnTypeRef.Array(ZnTypeRef.Double) },
            },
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
        values.Fields["Items"] = new ArrayValue();
        entity.AddComponent(new ComponentInstance(cls, values));
        return entity;
    }

    private static PropertyHandle Handle(DetailPanelViewModel vm) =>
        vm.Rows.Single(row => row.Handle?.Desc.Name == "Value").Handle!;

    private static double Read(Entity entity) =>
        ((ScalarValue)entity.Components[0].Values.Fields["Value"]).AsDouble();

    [Fact]
    public void EditingAValue_GoesThroughTheDocument_AsOneSetComponentValuesChange()
    {
        var (registry, document, first, _, history, selection) = Setup();
        using var vm = new DetailPanelViewModel(history, registry, selection,
            editors: new NullEditors(), document: document);
        selection.SetSelection(new[] { first });
        document.ClearDirty();
        var batches = new List<SceneChangeBatch>();
        document.Changed += batches.Add;

        Handle(vm).SetDouble(9);

        Assert.Equal(9, Read(first));
        Assert.True(document.IsDirty);
        SetComponentValuesChange change = Assert.IsType<SetComponentValuesChange>(Assert.Single(Assert.Single(batches).Changes));
        Assert.Equal(first.Id, change.Entity);
        Assert.Same(first.Components[0], change.Component);
        Assert.Equal(1, history.AppliedCount);
    }

    [Fact]
    public void UndoAfterSelectionMoves_RestoresTheOriginalEntity_ThroughTheDocument()
    {
        var (registry, document, first, second, history, selection) = Setup();
        using var vm = new DetailPanelViewModel(history, registry, selection,
            editors: new NullEditors(), document: document);
        selection.SetSelection(new[] { first });
        Handle(vm).SetDouble(9);
        selection.SetSelection(new[] { second }); // Programmatic selection is not in this history.
        var batches = new List<SceneChangeBatch>();
        document.Changed += batches.Add;

        history.Undo();

        Assert.Equal(1, Read(first));
        Assert.Equal(2, Read(second));
        ISceneChange change = Assert.Single(Assert.Single(batches).Changes);
        Assert.Equal(first.Id, change.Entity);
        Assert.Same(second, Assert.Single(selection.Selection));
    }

    [Fact]
    public void MultiTargetEdit_IsOneUndoStep_ForAllTargets()
    {
        var (registry, document, first, second, history, selection) = Setup();
        using var vm = new DetailPanelViewModel(history, registry, selection,
            editors: new NullEditors(), document: document);
        selection.SetSelection(new[] { first, second });
        var batches = new List<SceneChangeBatch>();
        document.Changed += batches.Add;

        Handle(vm).SetDouble(9);

        Assert.Equal(9, Read(first));
        Assert.Equal(9, Read(second));
        Assert.Equal(new[] { first.Id, second.Id }, Assert.Single(batches).Changes.Select(c => c.Entity));
        Assert.Equal(1, history.AppliedCount);

        selection.Clear();
        history.Undo();

        Assert.Equal(1, Read(first));
        Assert.Equal(2, Read(second));
    }

    [Fact]
    public void LiveEdit_CommitsAsOneUndoStep_AndCancelRestoresTheStart()
    {
        var (registry, document, first, _, history, selection) = Setup();
        using var vm = new DetailPanelViewModel(history, registry, selection,
            editors: new NullEditors(), document: document);
        selection.SetSelection(new[] { first });
        PropertyHandle handle = Handle(vm);

        int documentBatches = 0, panelNotifications = 0;
        document.Changed += _ => documentBatches++;
        vm.ValueChanged += () => panelNotifications++;

        handle.BeginLiveEdit();
        for (int i = 0; i < 50; i++)
        {
            handle.SetDouble(3 + i);
        }
        handle.EndLiveEdit();

        Assert.Equal(52, Read(first));
        Assert.Equal(1, history.AppliedCount);
        Assert.Equal(50, documentBatches); // 編集中は確定ごとに追従する(ライブ表示・ランタイム同期)

        // スクラブ 1 回の Undo / Redo は 1 つの記録 = 文書の変更通知もパネルの通知も 1 回(以前は確定の回数だけ飛んでいた)。
        documentBatches = panelNotifications = 0;
        history.Undo();
        Assert.Equal(1, Read(first));
        Assert.Equal((1, 1), (documentBatches, panelNotifications));
        history.Redo();
        Assert.Equal(52, Read(first));
        Assert.Equal((2, 2), (documentBatches, panelNotifications));
        history.Undo();
        Assert.Equal(1, Read(first));

        handle.BeginLiveEdit();
        handle.SetDouble(7);
        handle.CancelLiveEdit();

        Assert.Equal(1, Read(first));
        Assert.Equal(0, history.AppliedCount);
        Assert.True(history.CanRedo); // 取り消しは既存の Redo を消さない
    }

    [Fact]
    public void ObserverFailures_DoNotBlockOtherObservers_OrFaultTheHistory()
    {
        var (registry, document, first, _, history, selection) = Setup();
        using var vm = new DetailPanelViewModel(history, registry, selection,
            editors: new NullEditors(), document: document);
        selection.SetSelection(new[] { first });
        int notifications = 0;
        vm.ValueChanged += () => throw new InvalidOperationException("host observer failed");
        vm.ValueChanged += () => notifications++;

        // 観測者の例外は履歴が預かる(操作元へ投げない)。編集と Undo の両方で観測者へ届く。
        Handle(vm).SetDouble(9);
        history.Undo();

        Assert.Equal(2, notifications);
        Assert.Equal(1, Read(first));
        Assert.NotEmpty(history.ObserverErrors);
        Assert.False(history.IsFaulted);
        Assert.True(history.CanRedo);
    }

    [Fact]
    public void ForeignEntityWithSameId_IsNotWrittenThroughTheActiveDocument()
    {
        var (registry, document, first, _, history, selection) = Setup();
        Entity foreign = MakeEntity(first.Components[0].Type, "other document", 3);
        foreign.Id = first.Id;
        using var vm = new DetailPanelViewModel(history, registry, selection,
            editors: new NullEditors(), document: document);
        selection.SetSelection(new[] { foreign });
        document.ClearDirty();
        int documentChanges = 0;
        document.Changed += _ => documentChanges++;

        Handle(vm).SetDouble(9);

        Assert.Equal(0, documentChanges);
        Assert.False(document.IsDirty);
        Assert.Equal(1, Read(first));
        Assert.Equal(9, Read(foreign));
    }

    [Fact]
    public void ArrayElementAdd_AndItsUndo_KeepTheRowsInStep()
    {
        var (registry, document, first, _, history, selection) = Setup();
        using var vm = new DetailPanelViewModel(history, registry, selection,
            editors: new NullEditors(), document: document);
        selection.SetSelection(new[] { first });

        vm.Rows.Single(row => row.Handle?.Desc.Name == "Items").AddAction!();
        Assert.Single(ItemRows(vm));
        Assert.Single(((ArrayValue)first.Components[0].Values.Fields["Items"]).Items);

        history.Undo();

        Assert.Empty(ItemRows(vm));
        Assert.Empty(((ArrayValue)first.Components[0].Values.Fields["Items"]).Items);
    }

    [Fact]
    public void RefreshValues_RebuildsWhenAnArrayLengthChangedOutsideThePanel()
    {
        // 外からの操作(level.set 等)はハンドルを通らず文書の値だけを変える。値だけの変更でも要素数が変われば作り直す。
        var (registry, document, first, _, history, selection) = Setup();
        using var vm = new DetailPanelViewModel(history, registry, selection,
            editors: new NullEditors(), document: document);
        selection.SetSelection(new[] { first });
        Assert.Empty(ItemRows(vm));
        var values = (StructValue)first.Components[0].Values.Clone();
        values.Fields["Items"] = new ArrayValue { Items = { new ScalarValue(1.0), new ScalarValue(2.0) } };

        document.ApplyLocalChange(new SetComponentValuesChange(first.Id, first.Components[0], values));
        vm.RefreshValues(); // 本体では DetailPanelRefreshContribution が文書の変更通知で呼ぶ

        Assert.Equal(2, ItemRows(vm).Count());
    }

    private static IEnumerable<DetailRow> ItemRows(DetailPanelViewModel vm) =>
        vm.Rows.Single(row => row.Handle?.Desc.Name == "Items").Children.Where(child => child.IsArrayElement);
}
