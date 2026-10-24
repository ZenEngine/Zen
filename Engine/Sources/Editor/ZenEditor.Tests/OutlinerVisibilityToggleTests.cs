using System;
using System.Collections.Generic;
using System.Linq;
using Avalonia.Controls;
using Xunit;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.UndoRedo;
using ZenEditor.SceneOutliner.ViewModels;
using ZenEditor.UI;

namespace ZenEditor.Tests
{
    // Outliner の目アイコンとダブルクリック:
    //  - 複数選択中の行の目を押すと、その行の新しい状態が選択中の全エンティティへ一括適用される
    //  - 選択外の行 / 単独選択の目は自行だけ
    //  - 行のダブルクリック(ActivateItem)は F キーと同じ Viewport.FrameSelected を起動し、activation も publish する
    [Collection("AvaloniaStatics")] // TreeDataGrid の source = Avalonia の静的な弱イベント表を触る
    public sealed class OutlinerVisibilityToggleTests
    {
        private sealed class FakeOutlinerSource : IOutlinerDataSource
        {
            public LevelAsset? Level { get; set; }
#pragma warning disable CS0067
            public event Action? Changed;
            public event Action<SceneChangeBatch>? Edited;
#pragma warning restore CS0067
            public void SetSelectedEntities(IReadOnlyList<Entity> entities) { }
            public bool CanReparent(Entity entity, Entity? newParent) => false;
            public void Reparent(Entity entity, Entity? newParent, int index) { }
            public void DeleteEntities(IReadOnlyList<Entity> entities) { }
            public void Rename(Entity entity, string newName) { }
        }

        private sealed class RecordingCommands : ICommandRegistry
        {
            public List<string> Invoked { get; } = new();
#pragma warning disable CS0067
            public event Action? Changed;
#pragma warning restore CS0067
            public void Register(CommandDescriptor command) { }
            public bool TryGet(string id, out CommandDescriptor command) { command = null!; return false; }
            public bool CanExecute(string id, CommandContext context) => true;
            public bool TryInvoke(string id, CommandContext context) { Invoked.Add(id); return true; }
            public IReadOnlyCollection<CommandDescriptor> All => Array.Empty<CommandDescriptor>();
        }

        private sealed class RecordingActivation : IEntityActivationService
        {
            public List<Entity> Published { get; } = new();
            public event Action<Entity>? Activated;
            public void Publish(Entity entity) { Published.Add(entity); Activated?.Invoke(entity); }
        }

        private static (SceneOutlinerViewModel vm, EntityVisibilityService visibility, Entity[] entities) NewOutliner(
            ICommandRegistry? commands = null, IEntityActivationService? activation = null)
        {
            var level = new LevelAsset { Name = "L" };
            var entities = new[]
            {
                new Entity("A") { Id = new EntityId(1) },
                new Entity("B") { Id = new EntityId(2) },
                new Entity("C") { Id = new EntityId(3) },
            };
            foreach (Entity entity in entities)
            {
                level.Entities.Add(entity);
            }
            var visibility = new EntityVisibilityService();
            var vm = new SceneOutlinerViewModel(
                new FakeOutlinerSource { Level = level },
                new SelectionService(new UndoRedoHistory()),
                activation: activation,
                visibility: visibility,
                commands: commands);
            return (vm, visibility, entities);
        }

        private static EntityTreeItemViewModel Row(SceneOutlinerViewModel vm, Entity entity) =>
            vm.Source.Items.SelectMany(root => root.Children).OfType<EntityTreeItemViewModel>().First(row => row.Entity == entity);

        // 行 (0, i) = レベル行の i 番目の子。
        private static void SelectRows(SceneOutlinerViewModel vm, params int[] indices)
        {
            var selection = vm.Source.RowSelection!;
            selection.BeginBatchUpdate();
            foreach (int index in indices)
            {
                selection.Select(new IndexPath(0, index));
            }
            selection.EndBatchUpdate();
        }

        [Fact]
        public void EyeOnSelectedRow_AppliesToWholeSelection()
        {
            (SceneOutlinerViewModel vm, EntityVisibilityService visibility, Entity[] e) = NewOutliner();
            SelectRows(vm, 0, 1);
            Assert.Equal(2, vm.SelectedItems.Count);

            // A の目を閉じる → 選択中の A/B が隠れ、選択外の C は変わらない。
            Row(vm, e[0]).ToggleVisibilityCommand.Execute(null);
            Assert.True(visibility.IsEditorHidden(e[0].Id));
            Assert.True(visibility.IsEditorHidden(e[1].Id));
            Assert.False(visibility.IsEditorHidden(e[2].Id));

            // 再度 A の目を押す → 選択全体が開く(B も戻る)。
            Row(vm, e[0]).ToggleVisibilityCommand.Execute(null);
            Assert.False(visibility.IsEditorHidden(e[0].Id));
            Assert.False(visibility.IsEditorHidden(e[1].Id));
        }

        [Fact]
        public void EyeOnSelectedRow_UsesClickedRowsNewStateForAll()
        {
            (SceneOutlinerViewModel vm, EntityVisibilityService visibility, Entity[] e) = NewOutliner();
            visibility.SetEditorHidden(e[1].Id, true); // B だけ既に隠れている
            SelectRows(vm, 0, 1);

            // 開いている A の目を押す = 「閉じる」を選択全体へ → B は隠れたまま、A も隠れる。
            Row(vm, e[0]).ToggleVisibilityCommand.Execute(null);
            Assert.True(visibility.IsEditorHidden(e[0].Id));
            Assert.True(visibility.IsEditorHidden(e[1].Id));

            // 閉じている B の目を押す = 「開く」を選択全体へ → A も開く。
            Row(vm, e[1]).ToggleVisibilityCommand.Execute(null);
            Assert.False(visibility.IsEditorHidden(e[0].Id));
            Assert.False(visibility.IsEditorHidden(e[1].Id));
        }

        [Fact]
        public void EyeOnUnselectedRow_TogglesOnlyThatRow()
        {
            (SceneOutlinerViewModel vm, EntityVisibilityService visibility, Entity[] e) = NewOutliner();
            SelectRows(vm, 0, 1);

            Row(vm, e[2]).ToggleVisibilityCommand.Execute(null);
            Assert.False(visibility.IsEditorHidden(e[0].Id));
            Assert.False(visibility.IsEditorHidden(e[1].Id));
            Assert.True(visibility.IsEditorHidden(e[2].Id));
        }

        [Fact]
        public void DoubleClick_InvokesFrameSelected_AndPublishesActivation()
        {
            var commands = new RecordingCommands();
            var activation = new RecordingActivation();
            (SceneOutlinerViewModel vm, _, Entity[] e) = NewOutliner(commands, activation);
            SelectRows(vm, 1);

            vm.ActivateItem(Row(vm, e[1]));
            Assert.Equal(new[] { SceneOutlinerViewModel.ActivateFrameCommandId }, commands.Invoked);
            Assert.Equal(new[] { e[1] }, activation.Published);

            // レベル行(エンティティ以外)のダブルクリックは何もしない。
            vm.ActivateItem(vm.Source.Items.First());
            Assert.Single(commands.Invoked);
        }
    }
}
