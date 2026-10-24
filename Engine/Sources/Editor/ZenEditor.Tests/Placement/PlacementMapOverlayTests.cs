using System;
using System.Collections.Generic;
using Xunit;
using ZenEditor.Core.Assets;
using ZenEditor.Placement.Heatmap;
using ZenEditor.Placement.Model;
using ZenEditor.Placement.Recipe;
using ZenEditor.PlacementEditor.Integration;
using ZenEditor.WorldPartition.Model;

namespace ZenEditor.Tests.Placement
{
    /// <summary>
    /// L5 の地図ツール(ProceduralLandscape.md §8): セクタ統計 raw の往復・予算超過・バジェット JSON・領域の解釈・
    /// オーバーレイの座標と色(描画に依らない純関数部分)。
    /// </summary>
    public class PlacementMapOverlayTests
    {
        private static PlacementSectorStats MakeStats()
        {
            // 2×2 セクタ・型 2(layer 0 species 0 / layer 1 species 0)。
            var types = new List<PlacementStatsType>
            {
                new(AssetId.New(), 0, 0, 1),
                new(AssetId.New(), 1, 0, 0),
            };
            uint[] counts = { 5, 0, 12, 3 };
            uint[] pinned = { 0, 0, 2, 0 };
            uint[] essential = { 1, 0, 0, 0 };
            uint[] perType =
            {
                5, 0,  // (0,0)
                0, 0,  // (1,0)
                9, 3,  // (0,1)
                0, 3,  // (1,1)
            };
            byte[] raw = PlacementSectorStats.WriteRaw(2, 2, -64.0f, 32.0f, 128.0f, types, counts, pinned, essential, perType);
            Assert.True(PlacementSectorStats.TryParse(raw, out PlacementSectorStats stats));
            return stats;
        }

        [Fact]
        public void SectorStats_RoundTripsAndCountsTypesAndLayers()
        {
            PlacementSectorStats stats = MakeStats();
            Assert.Equal(2, stats.SectorsX);
            Assert.Equal(2, stats.Types.Count);
            Assert.Equal(-64.0f, stats.OriginX);
            Assert.Equal(12u, stats.Counts[stats.SectorIndex(0, 1)]);
            Assert.Equal(2, stats.TypeCount(stats.SectorIndex(0, 1)));
            Assert.Equal(0, stats.TypeCount(stats.SectorIndex(1, 0)));
            Assert.Equal(9u, stats.LayerCount(stats.SectorIndex(0, 1), 0));
            Assert.Equal(3u, stats.LayerCount(stats.SectorIndex(1, 1), 1));
            Assert.False(PlacementSectorStats.TryParse(new byte[16], out _));
        }

        [Fact]
        public void BudgetMap_FlagsLayersOverTheirMaxPerSector_AndRoundTripsJson()
        {
            PlacementSectorStats stats = MakeStats();
            var layers = new List<PlacementLayerDefinition>
            {
                new() { Name = "Trees", Budget = new PlacementBudgetDefinition { MaxPerSector = 8 } },
                new() { Name = "Rocks", Budget = new PlacementBudgetDefinition { MaxPerSector = 0 } }, // 無制限
            };
            PlacementBudgetMap budget = PlacementBudgetMap.FromStats(stats, layers);
            PlacementBudgetOverflow over = Assert.Single(budget.OverBudget);
            Assert.Equal((0, 1, 0, 9u, 8), (over.SectorX, over.SectorZ, over.Layer, over.Count, over.Max));
            Assert.True(budget.IsOverBudget(0, 1));
            Assert.False(budget.IsOverBudget(0, 0));
            Assert.Equal(2u, budget.PinnedCount(0, 1));

            PlacementBudgetMap? back = PlacementBudgetMap.FromJson(budget.ToJson());
            Assert.NotNull(back);
            Assert.Equal(budget.Counts, back!.Counts);
            Assert.Equal(budget.TypeCounts, back.TypeCounts);
            Assert.Single(back.OverBudget);
            Assert.Equal(128.0f, back.SectorMeters);

            MapSectorOverlay overlay = PlacementMapSource.ToOverlay(back);
            Assert.True(overlay.Warn[1 * 2 + 0]);
            Assert.Null(overlay.Labels[1]); // 空セクタはラベルなし
            Assert.StartsWith("12", overlay.Labels[2]);
            Assert.Contains("2 types", overlay.Labels[2]);
            Assert.Contains("1 type ·", overlay.Labels[0]);
        }

        [Fact]
        public void SectorRect_ParsesAndMapsWorldSelectionToSectors()
        {
            Assert.True(PlacementSectorRect.TryParse("3, 1, 0, 2", out PlacementSectorRect r));
            Assert.Equal(new PlacementSectorRect(0, 1, 3, 2), r);
            Assert.False(PlacementSectorRect.TryParse("1,2,3", out _));
            Assert.False(PlacementSectorRect.TryParse("a,b,c,d", out _));

            // 原点 (-64, 0)、4×4 セクタ。ワールド [0, 100] × [130, 250] → sx 0..1(x-origin = 64..164)、sz 1(130..250)。
            PlacementSectorRect? mapped = PlacementSectorRect.FromWorld(0, 130, 100, 250, -64, 0, 128, 4, 4);
            Assert.Equal(new PlacementSectorRect(0, 1, 1, 1), mapped);
            // セクタ境界ちょうどの右端は次のセクタに入らない。
            Assert.Equal(new PlacementSectorRect(0, 0, 0, 0), PlacementSectorRect.FromWorld(-64, 0, 64, 128, -64, 0, 128, 4, 4));
            // 地形の外 / はみ出しはクランプ。
            Assert.Null(PlacementSectorRect.FromWorld(1000, 1000, 1100, 1100, -64, 0, 128, 4, 4));
            Assert.Equal(new PlacementSectorRect(0, 0, 3, 3), PlacementSectorRect.FromWorld(-500, -500, 5000, 5000, -64, 0, 128, 4, 4));
        }

        [Fact]
        public void SectorOverlay_HitTestsWorldPoints_AndColorRampIsMonotonic()
        {
            var overlay = new MapSectorOverlay("Budget", 3, 2, 10, -20, 128, new uint[] { 1, 2, 3, 4, 5, 60 }, new string?[6], new bool[6]);
            Assert.True(overlay.TryGetSector(10 + 128 * 2 + 1, -20 + 128 + 5, out int sx, out int sz, out int index));
            Assert.Equal((2, 1, 5), (sx, sz, index));
            Assert.False(overlay.TryGetSector(9.9, 0, out _, out _, out _));
            Assert.False(overlay.TryGetSector(10 + 128 * 3, 0, out _, out _, out _));
            Assert.Equal(60u, overlay.MaxValue);
            Assert.Equal(10 + 3 * 128.0, overlay.MaxX);

            Assert.Equal(0u, MapOverlayColors.SectorArgb(0, 10));
            uint low = MapOverlayColors.SectorArgb(1, 10), high = MapOverlayColors.SectorArgb(10, 10);
            Assert.Equal(0x70u, low >> 24);
            byte Red(uint argb) => (byte)(argb >> 16);
            byte Green(uint argb) => (byte)(argb >> 8);
            Assert.True(Red(high) > Red(low), "多いほど赤");
            Assert.True(Green(high) < Green(low), "多いほど緑が減る");
        }

        [Fact]
        public void MapState_OverlaySetters_Invalidate()
        {
            var state = new WorldMapState();
            int invalidations = 0;
            state.Invalidated += () => invalidations++;
            var image = new MapImageOverlay("Heat", 2, 2, new byte[16], 0, 0, 256, 256);
            state.SetImageOverlay(image);
            state.SetSectorOverlay(new MapSectorOverlay("Budget", 1, 1, 0, 0, 128, new uint[] { 1 }, new string?[1], new bool[1]));
            Assert.Same(image, state.ImageOverlay);
            Assert.NotNull(state.SectorOverlay);
            state.ClearOverlays();
            Assert.Null(state.ImageOverlay);
            Assert.Null(state.SectorOverlay);
            Assert.Equal(3, invalidations);
        }
    }
}
