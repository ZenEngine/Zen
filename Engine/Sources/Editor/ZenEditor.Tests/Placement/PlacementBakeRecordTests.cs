using System.IO;
using Xunit;
using ZenEditor.App.Viewport;
using ZenEditor.Placement.Recipe;
using ZenEditor.Primitives;
using ZenEditor.Core.Assets;

namespace ZenEditor.Tests.Placement
{
    /// <summary>
    /// 焼き込み配置の自動焼き直し(ProceduralLandscape.md §13.17)の土台: 焼き設定の記録(product の隣の .bake.json)と、
    /// 地形の中身が変わった通知(塗り / 生成物の経路 = NotifyTerrainAssetChanged でも出る)。
    /// </summary>
    public sealed class PlacementBakeRecordTests
    {
        [Fact]
        public void Record_RoundTripsBesideTheProduct_AndMissingOrBrokenIsNull()
        {
            string dir = Path.Combine(Path.GetTempPath(), "ZenPlacementRecord_" + System.Guid.NewGuid().ToString("N"));
            Directory.CreateDirectory(dir);
            try
            {
                string product = Path.Combine(dir, "PL_Test_Placement.znasset");
                Assert.Null(PlacementBakeRecord.Load(product)); // 記録なし

                new PlacementBakeRecord { VegetationSets = { "/Game/B_Trees.znasset", "/Game/B_Rocks.znasset" }, Seed = 7, Terrain = "/Game/T.znasset" }.Write(product);
                Assert.Equal(product + ".bake.json", PlacementBakeRecord.PathFor(product));
                PlacementBakeRecord? back = PlacementBakeRecord.Load(product);
                Assert.NotNull(back);
                Assert.Equal(new[] { "/Game/B_Trees.znasset", "/Game/B_Rocks.znasset" }, back!.VegetationSets);
                Assert.Equal(7, back.Seed);
                Assert.Equal("/Game/T.znasset", back.Terrain);

                File.WriteAllText(PlacementBakeRecord.PathFor(product), "{ not json");
                Assert.Null(PlacementBakeRecord.Load(product)); // 壊れている = 自動焼き直ししない(例外を出さない)
            }
            finally
            {
                Directory.Delete(dir, true);
            }
        }

        [Fact]
        public void TerrainContentChanged_FiresForAssetChangesAndDirectNotifications()
        {
            var state = new TerrainToolState();
            var seen = new System.Collections.Generic.List<AssetId>();
            state.TerrainContentChanged += seen.Add;
            var terrain = new TerrainAsset();
            state.NotifyTerrainAssetChanged(terrain); // 塗り / 生成物の経路
            AssetId other = AssetId.New();
            state.NotifyTerrainContentChanged(other); // 高さのストローク / Undo / 層の操作の経路
            Assert.Equal(new[] { terrain.AssetId, other }, seen);
        }
    }
}
