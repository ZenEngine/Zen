using System;
using System.Collections.Generic;
using System.Linq;
using System.Threading;
using System.Threading.Tasks;
using Avalonia.Controls;
using Avalonia.Headless.XUnit;
using Avalonia.Threading;
using Xunit;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Entities;
using ZenEditor.UI;
using ZenEditor.UndoRedo;
using ZenEditor.WorldPartition;
using ZenEditor.WorldPartition.Model;
using ZenEditor.WorldPartition.Scene;
using ZenEditor.WorldPartition.Views;

namespace ZenEditor.UITests
{
    /// <summary>
    /// World Partition タブのヘッドレステスト: VM がアクティブレベルの配置物を地図へ流し、
    /// 地図の選択がエディタ選択(ISelectionService)へ、エディタ選択が地図へ写ること。
    /// セルサイズの編集がレベル拡張へ書かれ dirty になること。タブ窓で開閉できること。
    /// </summary>
    public sealed class WorldPartitionViewTests
    {
        private sealed class FakeSceneService : ISceneService
        {
            public LevelAsset? ActiveScene => ActiveDocument?.Asset as LevelAsset;
            public EntityDocument? ActiveDocument { get; private set; }
            public AssetId ActiveSceneId { get; private set; }

            public event Action? ActiveSceneChanged;
            public event Action? SceneContentChanged;
            public event Action<SceneChangeBatch>? Edited { add { } remove { } }

            public void Open(EntityDocument document, AssetId id)
            {
                ActiveDocument = document;
                ActiveSceneId = id;
                ActiveSceneChanged?.Invoke();
            }

            public Task<bool> OpenSceneAsync(AssetId scene, CancellationToken cancellationToken = default) => Task.FromResult(false);
            public System.Threading.Tasks.Task<ZenEditor.Core.Assets.EntityDocument?> PrepareSceneAsync(AssetId scene, System.Threading.CancellationToken cancellationToken = default) => throw new System.NotSupportedException();
            public void ActivateScene(ZenEditor.Core.Assets.EntityDocument document, AssetId scene) => throw new System.NotSupportedException();
            public void NewEmptyScene(string name) { }
            public Task<string?> SaveActiveSceneAsAsync(string targetFolderVirtual, string baseName) => Task.FromResult<string?>(null);
            public void NotifyContentChanged() => SceneContentChanged?.Invoke();
        }

        private static ComponentInstance Transform(float x, float z)
        {
            var values = new StructValue();
            var t = new StructValue();
            t.Fields["_x"] = new ScalarValue(x);
            t.Fields["_y"] = new ScalarValue(0f);
            t.Fields["_z"] = new ScalarValue(z);
            values.Fields["_translation"] = t;
            return new ComponentInstance(new ZnClass { Id = "TransformComponent", Name = "TransformComponent" }, values, isTransform: true);
        }

        private static (FakeSceneService Scene, SelectionService Selection, WorldPartitionLevelExtension Settings, EntityDocument Doc, Entity A, Entity B) Fixture()
        {
            var settings = new WorldPartitionLevelExtension();
            var level = new LevelAsset { Name = "Town" };
            var a = new Entity { Id = new EntityId(1), Name = "A" };
            a.AddComponent(Transform(10, 10));
            var b = new Entity { Id = new EntityId(2), Name = "B" };
            b.AddComponent(Transform(300, -200));
            level.Entities.Add(a);
            level.Entities.Add(b);
            var doc = new EntityDocument(level, new UndoRedoHistory(), new[] { settings });
            var scene = new FakeSceneService();
            scene.Open(doc, AssetId.New());
            return (scene, new SelectionService(), settings, doc, a, b);
        }

        private static WorldPartitionViewModel NewVm((FakeSceneService Scene, SelectionService Selection, WorldPartitionLevelExtension Settings, EntityDocument Doc, Entity A, Entity B) f) =>
            new(f.Scene, f.Selection, f.Settings, new LoadedRegionStore(() => System.IO.Path.Combine(System.IO.Path.GetTempPath(), "ZenWpUiTests")), NullFootprintProvider.Instance);

        [AvaloniaFact]
        public void ViewModel_FeedsEntitiesIntoMap_AndFollowsLevel()
        {
            var f = Fixture();
            using WorldPartitionViewModel vm = NewVm(f);

            Assert.Equal("World Partition - Town", vm.TabTitle);
            Assert.Equal(2, vm.EntityCount);
            Assert.Contains(vm.Map.Items, i => i.Id == f.B.Id && Math.Abs(i.X - 300) < 1e-3 && Math.Abs(i.Z + 200) < 1e-3);

            // 配置物が増えたら再収集される。
            var c = new Entity { Id = new EntityId(3), Name = "C" };
            c.AddComponent(Transform(-5, -5));
            f.Doc.Asset.Entities.Add(c);
            f.Scene.NotifyContentChanged();
            Assert.Equal(3, vm.EntityCount);
        }

        [AvaloniaFact]
        public void MapSelection_PublishesEntities_AndEditorSelectionHighlightsMap()
        {
            var f = Fixture();
            using WorldPartitionViewModel vm = NewVm(f);
            var view = new WorldPartitionView { DataContext = vm };
            var window = new Window { Content = view, Width = 800, Height = 600 };
            window.Show();
            Dispatcher.UIThread.RunJobs();

            // 地図 → エディタ選択(source=VM)。
            vm.Map.Camera.SetViewSize(800, 600);
            vm.Map.Camera.Set(10, 10, 1); // A が画面中央
            vm.Map.PointerDown(400, 300, MapButton.Left, MapModifiers.None);
            vm.Map.PointerUp(400, 300, MapButton.Left, MapModifiers.None);
            Assert.Equal(new object[] { f.A }, f.Selection.Selection);

            // エディタ選択 → 地図のハイライト。
            f.Selection.SetSelection(new object[] { f.B }, source: this);
            Assert.True(vm.Map.IsSelected(f.B.Id));
            Assert.False(vm.Map.IsSelected(f.A.Id));

            window.Close();
        }

        [AvaloniaFact]
        public void CellSizeEdit_WritesLevelSettings_AndMarksDirty()
        {
            var f = Fixture();
            using WorldPartitionViewModel vm = NewVm(f);
            Assert.False(f.Doc.IsDirty);

            vm.CellSize = 256;
            vm.OriginX = 8;

            Assert.Equal(new WorldPartitionGrid(256, 8, 0), f.Settings.GridOf(f.Doc));
            Assert.Equal(256, vm.Map.Grid.CellSize);
            Assert.True(f.Doc.IsDirty);
        }

        [AvaloniaFact]
        public void RegionCommands_UpdateListAndSummary()
        {
            var f = Fixture();
            using WorldPartitionViewModel vm = NewVm(f);

            Assert.False(vm.LoadSelectionCommand.CanExecute(null));
            vm.Map.SelectCells(new CellRect(0, 0, 1, 1));
            Assert.True(vm.LoadSelectionCommand.CanExecute(null));
            vm.LoadSelectionCommand.Execute(null);
            Assert.Single(vm.Regions);
            Assert.StartsWith("1 regions / 4 cells", vm.LoadedSummary);

            vm.RemoveRegionCommand.Execute(vm.Regions[0]);
            Assert.Empty(vm.Regions);
        }

        [AvaloniaFact]
        public void OpensAsTab_AndDisposesOnClose()
        {
            var f = Fixture();
            WorldPartitionViewModel vm = NewVm(f);
            var view = new WorldPartitionView { DataContext = vm };
            var key = new object();
            EditorTab tab = EditorTabWindow.Open(view, vm, key);
            Dispatcher.UIThread.RunJobs();

            Assert.Equal("World Partition - Town", tab.Title);
            Assert.True(EditorTabWindow.TryActivateExisting(key));

            tab.Close();
            Dispatcher.UIThread.RunJobs();
            // 閉じた後はレベル変化を追わない(購読解除済み)。
            f.Scene.NotifyContentChanged();
            Assert.Null(EditorTabWindow.Find(key));
            foreach (EditorTabWindow w in EditorTabWindow.OpenWindows.ToList())
            {
                w.Close();
            }
        }
    }
}
