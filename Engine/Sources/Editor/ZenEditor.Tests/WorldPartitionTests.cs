using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using Xunit;
using ZenEditor.Core.Assets;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Entities;
using ZenEditor.UndoRedo;
using ZenEditor.WorldPartition.Model;
using ZenEditor.WorldPartition.Scene;

namespace ZenEditor.Tests
{
    /// <summary>
    /// World Partition エディタの純関数部分: セル矩形の差分・ロード領域の追加/解除・グリッド写像・
    /// カメラのズーム不変量・矩形ドラッグ→セル選択/即ロード・配置物ヒット・階層 TRS の合成・
    /// レベル拡張ブロブとユーザー状態ファイルの往復。
    /// </summary>
    public class WorldPartitionTests
    {
        // ---- CellRect ----

        [Fact]
        public void CellRect_Subtract_SplitsIntoFourBands()
        {
            var outer = new CellRect(0, 0, 9, 9);
            var hole = new CellRect(3, 3, 5, 5);
            IReadOnlyList<CellRect> parts = outer.Subtract(hole);

            Assert.Equal(4, parts.Count);
            long total = parts.Sum(p => p.CellCount);
            Assert.Equal(outer.CellCount - hole.CellCount, total);
            // 片同士は重ならず、穴のセルはどれにも含まれない。
            for (int i = 0; i < parts.Count; i++)
            {
                Assert.False(parts[i].Intersects(hole));
                for (int j = i + 1; j < parts.Count; j++)
                {
                    Assert.False(parts[i].Intersects(parts[j]));
                }
            }
        }

        [Fact]
        public void CellRect_Subtract_NonOverlapping_ReturnsSelf()
        {
            var a = new CellRect(0, 0, 1, 1);
            Assert.Equal(new[] { a }, a.Subtract(new CellRect(5, 5, 6, 6)));
            Assert.Empty(a.Subtract(new CellRect(-1, -1, 2, 2))); // 完全に覆われる
        }

        // ---- LoadedRegionSet ----

        [Fact]
        public void RegionSet_LoadUnload_TracksCells()
        {
            var set = new LoadedRegionSet();
            int changes = 0;
            set.Changed += () => changes++;

            Assert.True(set.Load(new CellRect(0, 0, 3, 3)));
            Assert.False(set.Load(new CellRect(1, 1, 2, 2))); // 既に覆われている
            Assert.True(set.IsLoaded(2, 2));
            Assert.False(set.IsLoaded(4, 0));

            Assert.True(set.Unload(new CellRect(1, 1, 2, 2)));
            Assert.False(set.IsLoaded(1, 1));
            Assert.True(set.IsLoaded(0, 0));
            Assert.True(set.IsLoaded(3, 3));
            Assert.False(set.Unload(new CellRect(10, 10, 11, 11)));
            Assert.Equal(2, changes);

            // 大きい矩形を足すと内側の細片は吸収される。
            set.Load(new CellRect(-1, -1, 5, 5));
            Assert.Single(set.Regions);
        }

        // ---- Grid ----

        [Fact]
        public void Grid_MapsWorldToCells_WithOriginAndNegatives()
        {
            var grid = new WorldPartitionGrid(10, OriginX: 5, OriginZ: -5);
            Assert.Equal(0, grid.CellX(5));
            Assert.Equal(-1, grid.CellX(4.9));
            Assert.Equal(1, grid.CellZ(5));
            Assert.Equal(new CellRect(-1, 0, 1, 1), grid.CellsCovering(15, 12, 3, -5));
            (double x0, double z0, double x1, double z1) = grid.WorldBounds(new CellRect(0, 0, 1, 1));
            Assert.Equal((5, -5, 25, 15), (x0, z0, x1, z1));
            Assert.Equal(WorldPartitionGrid.MinCellSize, new WorldPartitionGrid(0).Sanitized().CellSize);
        }

        // ---- Camera ----

        [Fact]
        public void Camera_ZoomAt_KeepsWorldPointUnderCursor()
        {
            var cam = new MapCamera();
            cam.SetViewSize(800, 600);
            cam.Set(100, 200, 2);
            (double wx, double wz) = cam.ScreenToWorld(123, 456);
            cam.ZoomAt(123, 456, 1.5);
            (double wx2, double wz2) = cam.ScreenToWorld(123, 456);
            Assert.Equal(wx, wx2, 6);
            Assert.Equal(wz, wz2, 6);
            Assert.Equal(3, cam.Scale, 6);
        }

        [Fact]
        public void Camera_Fit_ContainsRect()
        {
            var cam = new MapCamera();
            cam.SetViewSize(400, 300);
            cam.Fit(-100, -50, 300, 150, paddingPx: 0);
            (double sx0, double sy0) = cam.WorldToScreen(-100, -50);
            (double sx1, double sy1) = cam.WorldToScreen(300, 150);
            Assert.True(sx0 >= -1e-6 && sy0 >= -1e-6 && sx1 <= 400 + 1e-6 && sy1 <= 300 + 1e-6);
        }

        // ---- WorldMapState(操作) ----

        private static WorldMapState NewState()
        {
            var state = new WorldMapState();
            state.Camera.SetViewSize(1000, 1000);
            state.SetGrid(new WorldPartitionGrid(10));
            state.Camera.Set(0, 0, 1); // 画面中心 = ワールド原点、1px = 1 単位
            return state;
        }

        [Fact]
        public void Marquee_Drag_SelectsCoveringCells_ThenLoadUnload()
        {
            WorldMapState state = NewState();
            // 画面 (500,500) = ワールド (0,0)。(505,505)→(534,528) はセル (0,0)..(3,2)。
            state.PointerDown(505, 505, MapButton.Left, MapModifiers.None);
            state.PointerMove(534, 528, MapModifiers.None);
            Assert.True(state.IsMarqueeDragging);
            state.PointerUp(534, 528, MapButton.Left, MapModifiers.None);

            Assert.Equal(new CellRect(0, 0, 3, 2), state.SelectedCells);
            Assert.True(state.LoadSelectedCells());
            Assert.True(state.Regions.IsLoaded(3, 2));
            Assert.True(state.UnloadSelectedCells());
            Assert.Empty(state.Regions.Regions);
        }

        [Fact]
        public void Marquee_WithShift_LoadsImmediately_WithCtrl_Unloads()
        {
            WorldMapState state = NewState();
            state.PointerDown(400, 400, MapButton.Left, MapModifiers.Shift);
            state.PointerMove(450, 450, MapModifiers.Shift);
            state.PointerUp(450, 450, MapButton.Left, MapModifiers.Shift);
            Assert.Null(state.SelectedCells);
            Assert.True(state.Regions.IsLoaded(-10, -10));
            Assert.True(state.Regions.IsLoaded(-5, -5));

            state.PointerDown(400, 400, MapButton.Left, MapModifiers.Ctrl);
            state.PointerMove(420, 420, MapModifiers.Ctrl);
            state.PointerUp(420, 420, MapButton.Left, MapModifiers.Ctrl);
            Assert.False(state.Regions.IsLoaded(-10, -10));
            Assert.True(state.Regions.IsLoaded(-5, -5));
        }

        [Fact]
        public void Click_HitsEntity_AndRequestsSelection_EmptyClickClearsCells()
        {
            WorldMapState state = NewState();
            var a = new EntityId(1);
            var b = new EntityId(2);
            state.SetItems(new[]
            {
                EntityMapItem.Point(a, "A", 100, 100),
                new EntityMapItem(b, "B", 0, 0, true, -50, -50, 50, 50),
            });
            IReadOnlyList<EntityId>? requested = null;
            state.EntitySelectionRequested += ids => requested = ids;

            state.PointerDown(602, 598, MapButton.Left, MapModifiers.None); // A の近傍(画面 600,600)
            state.PointerUp(602, 598, MapButton.Left, MapModifiers.None);
            Assert.Equal(new[] { a }, requested);
            Assert.True(state.IsSelected(a));

            state.PointerDown(480, 520, MapButton.Left, MapModifiers.Ctrl); // B の footprint 内 + Ctrl = 追加
            state.PointerUp(480, 520, MapButton.Left, MapModifiers.Ctrl);
            Assert.Equal(new[] { a, b }, requested!.OrderBy(i => i.Value));

            state.SelectCells(new CellRect(0, 0, 0, 0));
            state.PointerDown(900, 900, MapButton.Left, MapModifiers.None); // 何もない所
            state.PointerUp(900, 900, MapButton.Left, MapModifiers.None);
            Assert.Null(state.SelectedCells);
        }

        [Fact]
        public void MiddleDrag_Pans_AndWheelZooms()
        {
            WorldMapState state = NewState();
            state.PointerDown(500, 500, MapButton.Middle, MapModifiers.None);
            state.PointerMove(600, 550, MapModifiers.None);
            state.PointerUp(600, 550, MapButton.Middle, MapModifiers.None);
            Assert.Equal(-100, state.Camera.CenterX, 6);
            Assert.Equal(-50, state.Camera.CenterZ, 6);

            state.Wheel(500, 500, +1);
            Assert.True(state.Camera.Scale > 1);
            Assert.False(state.IsMarqueeDragging);
        }

        [Fact]
        public void SetGrid_ClearsCellSelection_KeepsRegions()
        {
            WorldMapState state = NewState();
            state.Regions.Load(new CellRect(0, 0, 1, 1));
            state.SelectCells(new CellRect(2, 2, 3, 3));
            state.SetGrid(new WorldPartitionGrid(20));
            Assert.Null(state.SelectedCells);
            Assert.Single(state.Regions.Regions);
        }

        [Fact]
        public void FitToContent_BeforeLayout_IsDeferredUntilSizeArrives()
        {
            var state = new WorldMapState();
            state.SetItems(new[] { EntityMapItem.Point(new EntityId(1), "A", 1000, 1000) });
            state.FitToContent(); // ViewWidth=1 の間は保留
            state.Camera.SetViewSize(500, 500);
            (double sx, double sy) = state.Camera.WorldToScreen(1000, 1000);
            Assert.InRange(sx, 0, 500);
            Assert.InRange(sy, 0, 500);
        }

        // ---- EntityMapCollector(階層 TRS) ----

        private static ZnClass TransformClass() => new() { Id = "TransformComponent", Name = "TransformComponent" };

        private static ComponentInstance Transform(float x, float y, float z, float scale = 1f, float yawDegrees = 0f)
        {
            var values = new StructValue();
            values.Fields["_translation"] = Vec3(x, y, z);
            values.Fields["_scale"] = Vec3(scale, scale, scale);
            var q = ZenEditor.Mathematics.Quaternion.FromRotationY(yawDegrees * MathF.PI / 180f);
            var rot = new StructValue();
            rot.Fields["_x"] = new ScalarValue(q.X);
            rot.Fields["_y"] = new ScalarValue(q.Y);
            rot.Fields["_z"] = new ScalarValue(q.Z);
            rot.Fields["_w"] = new ScalarValue(q.W);
            values.Fields["_rotation"] = rot;
            return new ComponentInstance(TransformClass(), values, isTransform: true);
        }

        private static StructValue Vec3(float x, float y, float z)
        {
            var v = new StructValue();
            v.Fields["_x"] = new ScalarValue(x);
            v.Fields["_y"] = new ScalarValue(y);
            v.Fields["_z"] = new ScalarValue(z);
            return v;
        }

        [Fact]
        public void Collector_ComposesParentTranslationScaleAndRotation()
        {
            var level = new LevelAsset { Name = "L" };
            var parent = new Entity { Id = new EntityId(1), Name = "P" };
            parent.AddComponent(Transform(100, 0, 0, scale: 2f, yawDegrees: 90f));
            var child = new Entity { Id = new EntityId(2), Name = "C" };
            child.AddComponent(Transform(10, 0, 0));
            var noTransform = new Entity { Id = new EntityId(3), Name = "N" };
            parent.Children.Add(child);
            parent.Children.Add(noTransform);
            level.Entities.Add(parent);

            List<EntityMapItem> items = EntityMapCollector.Collect(level, NullFootprintProvider.Instance);

            Assert.Equal(2, items.Count); // transform 無しは描かない
            EntityMapItem p = items.Single(i => i.Id == parent.Id);
            EntityMapItem c = items.Single(i => i.Id == child.Id);
            Assert.Equal(100, p.X, 4);
            Assert.Equal(0, p.Z, 4);
            // 子: 親スケール 2 → (20,0,0)、Y 軸 +90° 回転で X→-Z(右手系)、親平行移動 +100。
            Assert.Equal(100, c.X, 3);
            Assert.Equal(-20, c.Z, 3);
            Assert.False(c.HasFootprint);
        }

        private sealed class UnitBoxFootprints : IEntityFootprintProvider
        {
            public bool TryGetLocalBounds(Entity entity, out ZenEditor.Mathematics.Vector3 min, out ZenEditor.Mathematics.Vector3 max)
            {
                min = new ZenEditor.Mathematics.Vector3(-1, -1, -1);
                max = new ZenEditor.Mathematics.Vector3(1, 1, 1);
                return true;
            }

            public event Action? Changed { add { } remove { } }
        }

        [Fact]
        public void Collector_FootprintFollowsScaleAndRotation()
        {
            var level = new LevelAsset { Name = "L" };
            var e = new Entity { Id = new EntityId(1), Name = "E" };
            e.AddComponent(Transform(5, 0, 5, scale: 3f, yawDegrees: 45f));
            level.Entities.Add(e);

            EntityMapItem item = EntityMapCollector.Collect(level, new UnitBoxFootprints()).Single();
            Assert.True(item.HasFootprint);
            double half = 3 * Math.Sqrt(2); // 一辺 6 の箱を 45° 回すと XZ の包みは半幅 3√2
            Assert.Equal(5 - half, item.MinX, 3);
            Assert.Equal(5 + half, item.MaxX, 3);
            Assert.Equal(5 - half, item.MinZ, 3);
            Assert.Equal(5 + half, item.MaxZ, 3);
        }

        // ---- レベル拡張ブロブ ----

        [Fact]
        public void LevelExtension_RoundTripsThroughDocumentCaptureAndHydrate()
        {
            var extension = new WorldPartitionLevelExtension();
            var level = new LevelAsset { Name = "L" };
            var doc = new EntityDocument(level, new UndoRedoHistory(), new[] { extension });

            Assert.Equal(WorldPartitionGrid.Default, extension.GridOf(doc));
            Assert.Null(extension.Capture(doc)); // 既定値は書かない

            EntityDocument? changed = null;
            extension.Changed += d => changed = d;
            Assert.True(extension.Update(doc, new WorldPartitionGrid(128, 8, -8)));
            Assert.Same(doc, changed);
            Assert.True(doc.IsDirty);
            Assert.False(extension.Update(doc, new WorldPartitionGrid(128, 8, -8))); // 同値は no-op

            doc.Session.PrepareForSave();
            DocumentExtensionRecord record = Assert.Single(level.Extensions);
            Assert.Equal(WorldPartitionLevelExtension.ExtensionKind, record.Kind);

            var reopened = new EntityDocument(level, new UndoRedoHistory(), new[] { extension });
            Assert.Equal(new WorldPartitionGrid(128, 8, -8), extension.GridOf(reopened));
        }

        /// <summary>
        /// ストリーミングの有効化(opt-in)はレベルに保存され、cook が読む Read(asset) でも同じ値になる。
        /// 有効化だけ(格子は既定)でもブロブを書く(書かないと cook から見えない)。
        /// </summary>
        [Fact]
        public void LevelExtension_StreamingEnabledIsSavedAndReadByCook()
        {
            var extension = new WorldPartitionLevelExtension();
            var level = new LevelAsset { Name = "L" };
            var doc = new EntityDocument(level, new UndoRedoHistory(), new[] { extension });
            Assert.False(WorldPartitionLevelSettings.Read(level).Enabled); // 既定 = 分けない

            Assert.True(extension.SetStreamingEnabled(doc, true));
            Assert.True(doc.IsDirty);
            Assert.False(extension.SetStreamingEnabled(doc, true)); // 同値は no-op
            doc.Session.PrepareForSave();
            Assert.Single(level.Extensions);

            WorldPartitionLevelSettings read = WorldPartitionLevelSettings.Read(level);
            Assert.True(read.Enabled);
            Assert.Equal(WorldPartitionLevelSettings.DefaultCellSize, read.CellSize);

            Assert.True(extension.SetStreamingEnabled(doc, false));
            doc.Session.PrepareForSave();
            Assert.Empty(level.Extensions); // 既定値へ戻れば書かない
            Assert.False(WorldPartitionLevelSettings.Read(level).Enabled);
        }

        [Fact]
        public void LevelExtension_CorruptBlob_FallsBackToDefault()
        {
            Assert.Null(WorldPartitionLevelExtension.Decode(new byte[] { 0x7B, 0x21 }));
            var extension = new WorldPartitionLevelExtension();
            var level = new LevelAsset { Name = "L" };
            level.Extensions.Add(new DocumentExtensionRecord { Kind = WorldPartitionLevelExtension.ExtensionKind, Data = new byte[] { 0x7B } });
            var doc = new EntityDocument(level, new UndoRedoHistory(), new[] { extension });
            Assert.Equal(WorldPartitionGrid.Default, extension.GridOf(doc));
        }

        // ---- ユーザー状態ファイル ----

        [Fact]
        public void RegionStore_RoundTrips_AndDeletesWhenEmpty()
        {
            string dir = Path.Combine(Path.GetTempPath(), "ZenWpTests", Guid.NewGuid().ToString("N"));
            try
            {
                var store = new LoadedRegionStore(() => dir);
                AssetId level = AssetId.New();
                Assert.Empty(store.Load(level));

                var regions = new[] { new CellRect(0, 0, 3, 3), new CellRect(-2, 5, -1, 9) };
                store.Save(level, regions);
                Assert.True(File.Exists(store.PathFor(level)));
                Assert.Equal(regions, store.Load(level));

                store.Save(level, Array.Empty<CellRect>());
                Assert.False(File.Exists(store.PathFor(level)));

                store.Save(default, regions); // 未保存レベル(id 無し)は書かない
                Assert.Empty(Directory.Exists(dir) ? Directory.GetFiles(dir) : Array.Empty<string>());
            }
            finally
            {
                if (Directory.Exists(dir))
                {
                    Directory.Delete(dir, recursive: true);
                }
            }
        }
    }
}
