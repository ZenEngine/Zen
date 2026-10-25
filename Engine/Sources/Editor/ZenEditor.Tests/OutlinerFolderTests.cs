using System;
using System.Collections.Generic;
using System.Linq;
using System.Threading;
using System.Threading.Tasks;
using Avalonia.Controls;
using Xunit;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Serialization;
using ZenEditor.Core.Services;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Entities;
using ZenEditor.Reflection.Mock;
using ZenEditor.SceneOutliner.ViewModels;
using ZenEditor.UndoRedo;

namespace ZenEditor.Tests
{
    // アウトライナーのフォルダ(Docs/Design/OutlinerFolders.md):
    //  - 保存: Entity.FolderPath と空フォルダ(EntityAsset.Folders)が往復する
    //  - 操作(作成/改名・移動/解散/フォルダへ入れる)はそれぞれ 1 Undo。解散はエンティティを消さない
    //  - 表示: フォルダ(名前順)→ エンティティ。検索はフォルダ名にも当たる。D&D の可否
    //  - フォルダは状態を持たない: 目アイコンは中身の一時非表示をまとめて切り替え、表示は中身の集計
    [Collection("AvaloniaStatics")] // TreeDataGrid の source = Avalonia の静的な弱イベント表を触る
    public sealed class OutlinerFolderTests
    {
        private sealed class FakeScene : ISceneService
        {
            public EntityDocument? Document { get; set; }
            public LevelAsset? ActiveScene => Document?.Asset as LevelAsset;
            public EntityDocument? ActiveDocument => Document;
            public AssetId ActiveSceneId => default;
            public Task<bool> OpenSceneAsync(AssetId scene, CancellationToken cancellationToken = default)
                => Task.FromResult(false);
            public System.Threading.Tasks.Task<ZenEditor.Core.Assets.EntityDocument?> PrepareSceneAsync(AssetId scene, System.Threading.CancellationToken cancellationToken = default) => throw new System.NotSupportedException();
            public void ActivateScene(ZenEditor.Core.Assets.EntityDocument document, AssetId scene) => throw new System.NotSupportedException();
            public event Action? ActiveSceneChanged { add { } remove { } }
            public event Action? SceneContentChanged { add { } remove { } }
            // 反映は Dispatcher 経由になるので、テストは操作のあと Populate を直接呼ぶ。
            public event Action<SceneChangeBatch>? Edited { add { } remove { } }
            public void NewEmptyScene(string name) { }
            public Task<string?> SaveActiveSceneAsAsync(string targetFolderVirtual, string baseName) => Task.FromResult<string?>(null);
            public void NotifyContentChanged() { }
        }

        private sealed class Fixture
        {
            public UndoRedoHistory Undo { get; } = new();
            public EntityDocument Doc { get; }
            public SceneOutlinerDataSource Source { get; }
            public LevelAsset Level => (LevelAsset)Doc.Asset;

            public Fixture()
            {
                Doc = new EntityDocument(new LevelAsset { Name = "L" }, Undo);
                Source = new SceneOutlinerDataSource(new FakeScene { Document = Doc });
            }

            public Entity Create(string name, EntityId parent = default, string folder = "")
            {
                EntityId id = Doc.AllocateEntityId();
                Doc.ApplyLocalChange(new CreateEntity(id, parent, int.MaxValue, name));
                Doc.Index.TryGetEntity(id, out Entity entity);
                if (folder.Length > 0)
                {
                    Doc.ApplyLocalChange(new SetEntityFolder(id, folder));
                }
                return entity;
            }
        }

        // ===== 保存 =====

        [Fact]
        public void Record_RoundTripsFolderPathAndEmptyFolders()
        {
            TypeRegistry schema = MockSchemaProvider.Build();
            var asset = new LevelAsset { Name = "TestLevel" };
            asset.BindSchema(schema);
            asset.Entities.Add(new Entity("Sun") { Id = new EntityId(1), FolderPath = "Lights/Key" });
            asset.Entities.Add(new Entity("Floor") { Id = new EntityId(2) });
            asset.Folders.Add("Empty");

            byte[] bytes = new FieldTaggedSerializer().SerializeRuntime(asset);
            var loaded = (LevelAsset)new FieldTaggedSerializer().DeserializeRuntime(bytes, typeof(LevelAsset));
            LevelPersistence.Hydrate(loaded, new EntityFactory(schema));

            Assert.Equal("Lights/Key", loaded.Entities[0].FolderPath);
            Assert.Equal(string.Empty, loaded.Entities[1].FolderPath);
            Assert.Equal(new[] { "Empty" }, loaded.Folders);
            // 表示されるフォルダ = 明示 ∪ エンティティのフォルダの全祖先。
            Assert.Equal(new[] { "Empty", "Lights", "Lights/Key" }, EntityFolders.All(loaded));
        }

        [Fact]
        public void Clone_KeepsFolder()
        {
            ulong next = 10;
            var source = new Entity("A") { Id = new EntityId(1), FolderPath = "Props" };
            Entity clone = EntityCloner.Clone(source, () => new EntityId(++next), () => new ComponentId(++next));
            Assert.Equal("Props", clone.FolderPath);
        }

        [Fact]
        public void Path_NormalizesAndRebases()
        {
            Assert.Equal("A/B", EntityFolderPath.Normalize(" A//B/ "));
            Assert.Equal("A_B", EntityFolderPath.SanitizeLeaf(" A/B "));
            Assert.True(EntityFolderPath.IsSameOrUnder("A/B", "A"));
            Assert.False(EntityFolderPath.IsSameOrUnder("AB", "A")); // 前方一致ではなく段単位
            Assert.Equal("C/B", EntityFolderPath.Rebase("A/B", "A", "C"));
            Assert.Equal("B", EntityFolderPath.Rebase("A/B", "A", string.Empty));
        }

        // ===== 操作(データ源 = 実 EntityDocument)=====

        [Fact]
        public void CreateFolder_MovesOnlyRootsIn_AndIsOneUndo()
        {
            var f = new Fixture();
            Entity a = f.Create("A");
            Entity child = f.Create("Child", a.Id);
            int before = f.Undo.AppliedCount;

            f.Source.CreateFolder(EntityId.None, "Props", new[] { a, child });

            Assert.Equal("Props", a.FolderPath);
            Assert.Equal(string.Empty, child.FolderPath); // 子は親の下のまま(transform の親子を変えない)
            Assert.Contains("Props", f.Level.Folders);
            Assert.Equal(before + 1, f.Undo.AppliedCount);
            Assert.True(f.Doc.IsDirty);

            f.Undo.Undo();
            Assert.Equal(string.Empty, a.FolderPath);
            Assert.DoesNotContain("Props", f.Level.Folders);

            f.Undo.Redo();
            Assert.Equal("Props", a.FolderPath);
            Assert.Contains("Props", f.Level.Folders);
        }

        [Fact]
        public void MoveFolder_RebasesSubtree_MergesIntoExisting_AndRefusesOwnDescendant()
        {
            var f = new Fixture();
            Entity lamp = f.Create("Lamp", folder: "Lights/Indoor");
            Entity sun = f.Create("Sun", folder: "Lights");
            f.Source.CreateFolder(EntityId.None, "Lights/Empty", Array.Empty<Entity>());
            f.Source.CreateFolder(EntityId.None, "Fx", Array.Empty<Entity>());

            f.Source.MoveFolder(EntityId.None, "Lights", "Fx/Lighting");
            Assert.Equal("Fx/Lighting/Indoor", lamp.FolderPath);
            Assert.Equal("Fx/Lighting", sun.FolderPath);
            Assert.Contains("Fx/Lighting/Empty", f.Level.Folders);
            Assert.DoesNotContain(EntityFolders.All(f.Level), path => EntityFolderPath.IsSameOrUnder(path, "Lights"));

            // 1 Undo で全部戻る。
            f.Undo.Undo();
            Assert.Equal("Lights/Indoor", lamp.FolderPath);
            Assert.Equal("Lights", sun.FolderPath);
            Assert.Contains("Lights/Empty", f.Level.Folders);

            // 自分の配下へは動かせない(何も起きない)。
            int count = f.Undo.AppliedCount;
            f.Source.MoveFolder(EntityId.None, "Lights", "Lights/Indoor/X");
            Assert.Equal(count, f.Undo.AppliedCount);
            Assert.Equal("Lights/Indoor", lamp.FolderPath);

            // 既存フォルダへの改名 = 合流。
            f.Source.MoveFolder(EntityId.None, "Lights/Indoor", "Fx");
            Assert.Equal("Fx", lamp.FolderPath);
        }

        [Fact]
        public void DissolveFolders_IntoParent_KeepsEntities_OneUndo()
        {
            var f = new Fixture();
            Entity lamp = f.Create("Lamp", folder: "A/B/C");
            Entity b = f.Create("InB", folder: "A/B");
            f.Source.CreateFolder(EntityId.None, "A/B/Empty", Array.Empty<Entity>());
            int before = f.Undo.AppliedCount;

            // 親と子を両方選んで消す: B → A へ、A → ルートへ。エンティティは残る。
            f.Source.DissolveFolders(new[] { new FolderRef(EntityId.None, "A"), new FolderRef(EntityId.None, "A/B") });

            Assert.Equal(2, f.Level.Entities.Count);
            Assert.Equal("C", lamp.FolderPath);
            Assert.Equal(string.Empty, b.FolderPath);
            Assert.Equal(new[] { "C", "Empty" }, EntityFolders.All(f.Level));
            Assert.Equal(before + 1, f.Undo.AppliedCount);

            f.Undo.Undo();
            Assert.Equal("A/B/C", lamp.FolderPath);
            Assert.Equal("A/B", b.FolderPath);
            Assert.Contains("A/B/Empty", f.Level.Folders);
        }

        [Fact]
        public void MoveToFolder_BringsChildOutToRootAtIndex_OneUndo()
        {
            var f = new Fixture();
            Entity parent = f.Create("Parent");
            Entity child = f.Create("Child", parent.Id);
            Entity other = f.Create("Other");
            int before = f.Undo.AppliedCount;

            f.Source.MoveToFolder(new[] { child }, EntityId.None, "Props", index: 0);

            Assert.Equal(new[] { child, parent, other }, f.Level.Entities);
            Assert.Empty(parent.Children);
            Assert.Equal("Props", child.FolderPath);
            Assert.Equal(before + 1, f.Undo.AppliedCount);

            f.Undo.Undo();
            Assert.Equal(new[] { parent, other }, f.Level.Entities);
            Assert.Equal(new[] { child }, parent.Children);
            Assert.Equal(string.Empty, child.FolderPath);
        }

        [Fact]
        public void MoveToFolder_RefusesMovingAnEntityUnderItsOwnDescendant()
        {
            var f = new Fixture();
            Entity parent = f.Create("Parent");
            Entity child = f.Create("Child", parent.Id);
            int before = f.Undo.AppliedCount;

            // ドラッグでも付け替えの共通判定(EntityEdits.ReparentProblem)を通る: 自分の子孫の下へは入れない(木が循環する)。
            f.Source.MoveToFolder(new[] { parent }, child.Id, "Loop", index: -1);

            Assert.Equal(new[] { parent }, f.Level.Entities);
            Assert.Equal(new[] { child }, parent.Children);
            Assert.Equal(string.Empty, parent.FolderPath);
            Assert.Equal(before, f.Undo.AppliedCount);
        }

        [Fact]
        public void MoveToFolder_DroppingInPlace_IsNoChange()
        {
            var f = new Fixture();
            Entity a = f.Create("A");
            Entity b = f.Create("B");
            int before = f.Undo.AppliedCount;

            // B を A の直後(= 今の位置)へ落とす。位置もフォルダも変わらない = Undo・dirty を増やさない(PlanReparent と同じ規則)。
            f.Source.MoveToFolder(new[] { b }, EntityId.None, string.Empty, index: 1);
            f.Source.MoveToFolder(new[] { b }, EntityId.None, string.Empty, index: 2);
            f.Source.MoveToFolder(new[] { a, b }, EntityId.None, string.Empty, index: 0);
            Entity c = f.Create("C");
            before = f.Undo.AppliedCount;
            f.Source.MoveToFolder(new[] { a, b }, EntityId.None, string.Empty, index: 2); // 1 個ずつは動くが全体では元に戻る

            Assert.Equal(new[] { a, b, c }, f.Level.Entities);
            Assert.Equal(before, f.Undo.AppliedCount);
        }

        // ===== 表示(VM)=====

        private static SceneOutlinerViewModel NewOutliner(Fixture f, IEntityVisibilityService? visibility = null) =>
            new(f.Source, new SelectionService(f.Undo), visibility: visibility);

        private static IReadOnlyList<AbstractSceneOutlinerTreeItem> LevelRows(SceneOutlinerViewModel vm) =>
            vm.Source.Items.Single().Children;

        private static FolderTreeItem Folder(IEnumerable<AbstractSceneOutlinerTreeItem> rows, string name) =>
            rows.OfType<FolderTreeItem>().Single(row => row.DisplayName == name);

        private static IndexPath PathOf(SceneOutlinerViewModel vm, AbstractSceneOutlinerTreeItem row)
        {
            var indices = new List<int>();
            for (AbstractSceneOutlinerTreeItem? node = row; node != null; node = node.Parent)
            {
                IList<AbstractSceneOutlinerTreeItem> siblings = node.Parent?.Children ?? (IList<AbstractSceneOutlinerTreeItem>)vm.Source.Items.ToList();
                indices.Insert(0, siblings.IndexOf(node));
            }
            return new IndexPath(indices);
        }

        private static void Select(SceneOutlinerViewModel vm, params AbstractSceneOutlinerTreeItem[] rows)
        {
            var selection = vm.Source.RowSelection!;
            selection.BeginBatchUpdate();
            selection.Clear();
            foreach (AbstractSceneOutlinerTreeItem row in rows)
            {
                selection.Select(PathOf(vm, row));
            }
            selection.EndBatchUpdate();
        }

        [Fact]
        public void Populate_FoldersFirstByName_ThenEntities_EmptyFolderShown()
        {
            var f = new Fixture();
            f.Create("Floor");
            f.Create("Sun", folder: "lights");
            f.Create("Crate", folder: "Props");
            f.Source.CreateFolder(EntityId.None, "Empty", Array.Empty<Entity>());
            SceneOutlinerViewModel vm = NewOutliner(f);

            Assert.Equal(new[] { "Empty", "lights", "Props", "Floor" }, LevelRows(vm).Select(row => row.DisplayName));
            Assert.Equal("Folder", LevelRows(vm)[0].TypeLabel);
            Assert.Empty(Folder(LevelRows(vm), "Empty").Children);
            Assert.Equal(new[] { "Sun" }, Folder(LevelRows(vm), "lights").Children.Select(row => row.DisplayName));
        }

        [Fact]
        public void Search_MatchesFolderName_AndRevealsEntitiesInFolders()
        {
            var f = new Fixture();
            f.Create("Sun", folder: "Lights");
            f.Create("Crate", folder: "Props/Wood");
            f.Create("Floor");
            SceneOutlinerViewModel vm = NewOutliner(f);

            vm.SearchText = "crate";
            FolderTreeItem props = Folder(LevelRows(vm), "Props");
            Assert.Equal(new[] { "Props" }, LevelRows(vm).Select(row => row.DisplayName));
            Assert.Equal("Crate", Folder(props.Children, "Wood").Children.Single().DisplayName);

            vm.SearchText = "ligh";
            Assert.Equal(new[] { "Lights" }, LevelRows(vm).Select(row => row.DisplayName));

            // フォルダ移動でもノードは据え置き(展開状態を保つ)。
            vm.SearchText = string.Empty;
            Folder(LevelRows(vm), "Lights").IsExpanded = false;
            Folder(LevelRows(vm), "Lights").DisplayName = "Lighting"; // インライン改名の確定
            vm.Populate();
            Assert.False(Folder(LevelRows(vm), "Lighting").IsExpanded);
            Assert.Equal("Lighting", f.Level.Entities.Single(e => e.Name == "Sun").FolderPath);
        }

        [Fact]
        public void Drop_EntityAndFolderIntoFolder_FolderNotIntoEntity()
        {
            var f = new Fixture();
            Entity crate = f.Create("Crate");
            Entity floor = f.Create("Floor");
            f.Source.CreateFolder(EntityId.None, "Props", Array.Empty<Entity>());
            f.Source.CreateFolder(EntityId.None, "Lights", Array.Empty<Entity>());
            SceneOutlinerViewModel vm = NewOutliner(f);
            FolderTreeItem props = Folder(LevelRows(vm), "Props");
            FolderTreeItem lights = Folder(LevelRows(vm), "Lights");
            EntityTreeItemViewModel crateRow = LevelRows(vm).OfType<EntityTreeItemViewModel>().Single(r => r.Entity == crate);
            EntityTreeItemViewModel floorRow = LevelRows(vm).OfType<EntityTreeItemViewModel>().Single(r => r.Entity == floor);

            // フォルダはエンティティの子にならない。
            Assert.False(vm.CanDrop(new[] { lights }, floorRow, TreeDataGridRowDropPosition.Inside));
            // 自分の中へは落とせない。
            Assert.False(vm.CanDrop(new[] { props }, props, TreeDataGridRowDropPosition.Inside));

            int before = f.Undo.AppliedCount;
            vm.PerformDrop(new AbstractSceneOutlinerTreeItem[] { crateRow, lights }, props, TreeDataGridRowDropPosition.Inside);
            Assert.Equal("Props", crate.FolderPath);
            Assert.Contains("Props/Lights", f.Level.Folders);
            Assert.Equal(before + 1, f.Undo.AppliedCount); // 1 ドロップ = 1 Undo

            // レベル行へ落とすとフォルダから出る。
            vm.Populate();
            crateRow = Folder(LevelRows(vm), "Props").Children.OfType<EntityTreeItemViewModel>().Single();
            vm.PerformDrop(new[] { crateRow }, vm.Source.Items.Single(), TreeDataGridRowDropPosition.Inside);
            Assert.Equal(string.Empty, crate.FolderPath);
        }

        [Fact]
        public void FolderEye_TogglesContents_AndShowsAggregate()
        {
            var f = new Fixture();
            Entity sun = f.Create("Sun", folder: "Lights");
            Entity lamp = f.Create("Lamp", folder: "Lights/Indoor");
            Entity floor = f.Create("Floor");
            var visibility = new EntityVisibilityService();
            SceneOutlinerViewModel vm = NewOutliner(f, visibility);
            FolderTreeItem lights = Folder(LevelRows(vm), "Lights");
            Assert.True(lights.CanToggleVisibility);
            Assert.False(lights.IsHiddenInHierarchy);

            lights.ToggleVisibilityCommand.Execute(null);
            Assert.True(visibility.IsEditorHidden(sun.Id));
            Assert.True(visibility.IsEditorHidden(lamp.Id)); // サブフォルダの中身も
            Assert.False(visibility.IsEditorHidden(floor.Id));
            Assert.True(lights.IsHiddenInHierarchy);

            // 状態はエンティティ側にある: 1 つ見せればフォルダは「全部隠れている」ではなくなる。
            visibility.SetEditorHidden(sun.Id, false);
            Assert.False(lights.IsHiddenInHierarchy);

            // 空のフォルダは隠れている扱いにしない。
            f.Source.CreateFolder(EntityId.None, "Empty", Array.Empty<Entity>());
            vm.Populate();
            Assert.False(Folder(LevelRows(vm), "Empty").IsHiddenInHierarchy);
        }

        [Fact]
        public void DissolveSelectedFolders_KeepsEntities()
        {
            var f = new Fixture();
            Entity sun = f.Create("Sun", folder: "Lights");
            SceneOutlinerViewModel vm = NewOutliner(f);
            Select(vm, Folder(LevelRows(vm), "Lights"));
            Assert.Single(vm.SelectedItems);
            Assert.True(vm.CanDissolveSelectedFolders);

            vm.DissolveSelectedFolders();

            Assert.Single(f.Level.Entities);
            Assert.Equal(string.Empty, sun.FolderPath);
            Assert.Empty(EntityFolders.All(f.Level));
        }

        [Fact]
        public void DeleteSelected_Folder_DeletesItsContents_OneUndo()
        {
            var f = new Fixture();
            Entity sun = f.Create("Sun", folder: "Lights");
            Entity key = f.Create("Key", folder: "Lights/Indoor");
            Entity keyChild = f.Create("KeyChild", key.Id);
            Entity other = f.Create("Other");
            f.Source.CreateFolder(EntityId.None, "Lights/Empty", Array.Empty<Entity>());
            SceneOutlinerViewModel vm = NewOutliner(f);
            Select(vm, Folder(LevelRows(vm), "Lights"));
            int before = f.Undo.AppliedCount;

            vm.DeleteSelected();

            // 中のエンティティ(サブフォルダの中も・子孫も)とフォルダが消え、外は残る。1 操作 = 1 Undo。
            Assert.Equal(new[] { other }, f.Level.Entities);
            Assert.Empty(EntityFolders.All(f.Level));
            Assert.Equal(before + 1, f.Undo.AppliedCount);

            f.Undo.Undo();
            Assert.Equal(new[] { "Sun", "Key", "Other" }, f.Level.Entities.Select(e => e.Name));
            Assert.Equal(new[] { keyChild }, key.Children);
            Assert.Equal("Lights/Indoor", key.FolderPath);
            Assert.Contains("Lights/Empty", f.Level.Folders);
        }

        [Fact]
        public void CreateFolder_UnderSelectedFolder_WithUniqueName()
        {
            var f = new Fixture();
            f.Source.CreateFolder(EntityId.None, "Props", Array.Empty<Entity>());
            f.Source.CreateFolder(EntityId.None, "Props/NewFolder", Array.Empty<Entity>());
            SceneOutlinerViewModel vm = NewOutliner(f);
            Select(vm, Folder(LevelRows(vm), "Props"));

            vm.CreateFolder();

            Assert.Contains("Props/NewFolder1", f.Level.Folders);
        }

        // ===== v2: エンティティの下のフォルダ(持ち主 = エンティティ)=====

        [Fact]
        public void EntityFolders_GroupChildren_AndRoundTripThroughSave()
        {
            var f = new Fixture();
            Entity house = f.Create("House");
            Entity door = f.Create("Door", house.Id);
            Entity window = f.Create("Window", house.Id);
            f.Source.MoveToFolder(new[] { door }, house.Id, "Parts", index: -1);
            f.Source.CreateFolder(house.Id, "Empty", Array.Empty<Entity>());
            Assert.Equal(house.Children, new[] { door, window }); // transform の親子は変わらない
            Assert.Equal("Parts", door.FolderPath);

            // 行: House の下 = フォルダ(名前順)→ フォルダに入っていない子。同じ名前でもレベルのフォルダとは別物。
            f.Source.CreateFolder(EntityId.None, "Parts", Array.Empty<Entity>());
            SceneOutlinerViewModel vm = NewOutliner(f);
            EntityTreeItemViewModel houseRow = LevelRows(vm).OfType<EntityTreeItemViewModel>().Single();
            Assert.Equal(new[] { "Empty", "Parts", "Window" }, houseRow.Children.Select(row => row.DisplayName));
            FolderTreeItem parts = Folder(houseRow.Children, "Parts");
            Assert.Equal(house.Id, parts.FolderOwner);
            Assert.Same(door, ((EntityTreeItemViewModel)Assert.Single(parts.Children)).Entity);
            Assert.NotSame(parts, Folder(LevelRows(vm), "Parts"));

            // 保存 → 読み込み: 子の所属と空フォルダが戻る。
            f.Level.BindSchema(MockSchemaProvider.Build());
            f.Doc.Session.PrepareForSave();
            byte[] bytes = new FieldTaggedSerializer().SerializeRuntime(f.Level);
            var loaded = (LevelAsset)new FieldTaggedSerializer().DeserializeRuntime(bytes, typeof(LevelAsset));
            LevelPersistence.Hydrate(loaded, new EntityFactory(MockSchemaProvider.Build()));
            Entity reopenedHouse = loaded.Entities.Single(e => e.Name == "House");
            Assert.Equal("Parts", reopenedHouse.Children.Single(e => e.Name == "Door").FolderPath);
            Assert.Equal(new[] { "Empty" }, reopenedHouse.ChildFolders);
        }

        [Fact]
        public void CreateFolder_WithChildrenSelected_MakesItUnderTheirParent_AndInsideCommand()
        {
            var f = new Fixture();
            Entity house = f.Create("House");
            Entity door = f.Create("Door", house.Id);
            Entity window = f.Create("Window", house.Id);
            SceneOutlinerViewModel vm = NewOutliner(f);
            EntityTreeItemViewModel houseRow = LevelRows(vm).OfType<EntityTreeItemViewModel>().Single();
            Select(vm, houseRow.Children.ToArray());

            vm.CreateFolder();

            // 全部が同じ親の子 = その親の中に作り、選んだものを入れる。
            string folder = Assert.Single(house.ChildFolders);
            Assert.Equal(folder, door.FolderPath);
            Assert.Equal(folder, window.FolderPath);
            Assert.Empty(f.Level.Folders);

            // 「New Folder Inside」: エンティティ行 1 つを選び、その中に空のフォルダ。
            vm.Populate();
            Select(vm, LevelRows(vm).OfType<EntityTreeItemViewModel>().Single());
            Assert.True(vm.CanCreateFolderInside);
            vm.CreateFolderInside();
            Assert.Equal(2, house.ChildFolders.Count);
        }

        [Fact]
        public void CreateFolder_Twice_OnAChildMovedIntoAFolder_StaysUnderItsParent()
        {
            var f = new Fixture();
            Entity house = f.Create("House");
            Entity door = f.Create("Door", house.Id);
            SceneOutlinerViewModel vm = NewOutliner(f);
            EntityTreeItemViewModel HouseRow() => LevelRows(vm).OfType<EntityTreeItemViewModel>().Single();
            Select(vm, HouseRow().Children.OfType<EntityTreeItemViewModel>().Single());
            vm.CreateFolder();
            string first = Assert.Single(house.ChildFolders);
            Assert.Equal(first, door.FolderPath);

            // 表示を更新 → フォルダの中へ移った Door を選んでもう一度(親リンクが消えていると持ち主をレベルと取り違える)。
            vm.Populate();
            EntityTreeItemViewModel doorRow = Folder(HouseRow().Children, first).Children.OfType<EntityTreeItemViewModel>().Single();
            Select(vm, doorRow);
            vm.CreateFolder();

            Assert.Empty(f.Level.Folders);
            Assert.Equal(2, house.ChildFolders.Count);
            Assert.StartsWith(first + "/", door.FolderPath);
        }

        [Fact]
        public void Drop_ParentTogetherWithItsFolder_MovesTheParent()
        {
            var f = new Fixture();
            Entity house = f.Create("House");
            Entity shed = f.Create("Shed");
            Entity door = f.Create("Door", house.Id);
            f.Source.MoveToFolder(new[] { door }, house.Id, "Parts", index: -1);
            SceneOutlinerViewModel vm = NewOutliner(f);
            EntityTreeItemViewModel houseRow = LevelRows(vm).OfType<EntityTreeItemViewModel>().Single(r => r.Entity == house);
            EntityTreeItemViewModel shedRow = LevelRows(vm).OfType<EntityTreeItemViewModel>().Single(r => r.Entity == shed);
            FolderTreeItem parts = Folder(houseRow.Children, "Parts");

            // House と、その中のフォルダ Parts を一緒に選んで Shed の中へ: Parts は House ごと動く(単独の移動として拒否しない)。
            var dragged = new AbstractSceneOutlinerTreeItem[] { houseRow, parts };
            Assert.True(vm.CanDrop(dragged, shedRow, TreeDataGridRowDropPosition.Inside));
            vm.PerformDrop(dragged, shedRow, TreeDataGridRowDropPosition.Inside);
            Assert.Equal(new[] { house }, shed.Children);
            Assert.Equal("Parts", door.FolderPath); // House の中のフォルダはそのまま
        }

        [Fact]
        public void Reparent_ClearsTheFolder_UndoRestoresIt()
        {
            var f = new Fixture();
            Entity house = f.Create("House");
            Entity shed = f.Create("Shed");
            Entity door = f.Create("Door", house.Id);
            f.Source.MoveToFolder(new[] { door }, house.Id, "Parts", index: -1);

            f.Doc.ApplyLocalChange(new ReparentEntity(door.Id, shed.Id, 0));
            Assert.Equal(string.Empty, door.FolderPath); // 古い持ち主のパスを持ち込まない

            f.Undo.Undo();
            Assert.Equal(new[] { door }, house.Children);
            Assert.Equal("Parts", door.FolderPath);
        }

        [Fact]
        public void Drop_EntityIntoAnotherEntitysFolder_Reparents_FolderStaysWithinItsOwner()
        {
            var f = new Fixture();
            Entity house = f.Create("House");
            Entity crate = f.Create("Crate", folder: "Props");
            f.Source.CreateFolder(house.Id, "Parts", Array.Empty<Entity>());
            SceneOutlinerViewModel vm = NewOutliner(f);
            EntityTreeItemViewModel houseRow = LevelRows(vm).OfType<EntityTreeItemViewModel>().Single(r => r.Entity == house);
            FolderTreeItem parts = Folder(houseRow.Children, "Parts");
            FolderTreeItem props = Folder(LevelRows(vm), "Props");
            EntityTreeItemViewModel crateRow = props.Children.OfType<EntityTreeItemViewModel>().Single();

            // フォルダは持ち主をまたげない。
            Assert.False(vm.CanDrop(new[] { props }, parts, TreeDataGridRowDropPosition.Inside));

            int before = f.Undo.AppliedCount;
            vm.PerformDrop(new[] { crateRow }, parts, TreeDataGridRowDropPosition.Inside);
            Assert.Equal(new[] { crate }, house.Children);        // House の子になり
            Assert.Equal("Parts", crate.FolderPath);              // House の Parts に入る
            Assert.Equal(before + 1, f.Undo.AppliedCount);         // 1 ドロップ = 1 Undo

            f.Undo.Undo();
            Assert.Contains(crate, f.Level.Entities);
            Assert.Equal("Props", crate.FolderPath);
        }

        [Fact]
        public void DeleteSelected_EntityFolder_DeletesItsChildren()
        {
            var f = new Fixture();
            Entity house = f.Create("House");
            Entity door = f.Create("Door", house.Id);
            Entity window = f.Create("Window", house.Id);
            f.Source.MoveToFolder(new[] { door }, house.Id, "Parts", index: -1);
            SceneOutlinerViewModel vm = NewOutliner(f);
            EntityTreeItemViewModel houseRow = LevelRows(vm).OfType<EntityTreeItemViewModel>().Single();
            Select(vm, Folder(houseRow.Children, "Parts"));

            vm.DeleteSelected();

            Assert.Equal(new[] { window }, house.Children);
            Assert.Empty(house.ChildFolders);
            f.Undo.Undo();
            Assert.Equal(new[] { door, window }, house.Children);
            Assert.Equal("Parts", door.FolderPath);
        }
    }
}
