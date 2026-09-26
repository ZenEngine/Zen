using System;
using System.Collections.Generic;
using System.Linq;
using Avalonia.Controls;
using Avalonia.Headless.XUnit;
using Avalonia.VisualTree;
using Xunit;
using ZenEditor.App.Viewport;
using ZenEditor.App.ViewModels;
using ZenEditor.App.Views;
using ZenEditor.Core.Assets;
using ZenEditor.DetailPanel;
using ZenEditor.DetailPanel.ViewModels;
using ZenEditor.UI;
using ZenEditor.UndoRedo;

namespace ZenEditor.UITests
{
    /// <summary>
    /// Terrain パネル(ProceduralLandscape.md §8.2 (g))。数値は既存の詳細パネルを流用し、出し分けはパネル専用の
    /// customization(表示条件の属性は使わない)。道具タイル = ブラシの ON/OFF と種類。
    /// </summary>
    public sealed class TerrainToolPanelTests
    {
        private static List<string> Headers(DetailPanelViewModel details) => details.Rows.Select(r => r.Header).ToList();

        private static DetailRow Row(DetailPanelViewModel details, string header) =>
            details.Rows.First(r => r.Header == header && r.Handle != null);

        [AvaloniaFact]
        public void BrushDetails_ShowsTargetHeightOnlyForFlatten_AndWritesBrushState()
        {
            var viewport = new ViewportService();
            using var panel = new TerrainToolPanelViewModel(viewport, new TerrainToolState(), new CommandRegistry(), new UndoRedoHistory());

            Assert.Contains("半径 (m)", Headers(panel.BrushDetails));
            Assert.DoesNotContain("目標高さ (m)", Headers(panel.BrushDetails));

            panel.SelectToolCommand.Execute("2"); // 均す = ブラシ ON + Flatten
            panel.OnBrushChanged();
            Assert.True(viewport.TerrainBrush.Enabled);
            Assert.Equal((byte)2, viewport.TerrainBrush.Mode);
            // 既定 = 開始地点の高さに均す → 目標高さは出さない。オフにすると出る。
            Assert.Contains("開始点に均す", Headers(panel.BrushDetails));
            Assert.DoesNotContain("目標高さ (m)", Headers(panel.BrushDetails));
            Row(panel.BrushDetails, "開始点に均す").Handle!.SetBool(false);
            Assert.False(viewport.TerrainBrush.FlattenFromStart);
            panel.BrushDetails.Refresh();
            Assert.Contains("目標高さ (m)", Headers(panel.BrushDetails));

            panel.SelectToolCommand.Execute("4"); // 消す
            panel.OnBrushChanged();
            Assert.True(panel.IsToolErase);
            Assert.DoesNotContain("目標高さ (m)", Headers(panel.BrushDetails));
            panel.SelectToolCommand.Execute("2");
            panel.OnBrushChanged();

            Row(panel.BrushDetails, "半径 (m)").Handle!.SetDouble(20.0); // 詳細パネルでの編集 → ブラシ状態(真実)へ
            Assert.Contains("雨粒の数", Headers(panel.ErosionDetails));
            Assert.Equal(20.0f, viewport.TerrainBrush.Radius);

            viewport.SetTerrainBrush(viewport.TerrainBrush with { Radius = 3.0f }); // 外から([ ] 等)→ 詳細パネルへ
            panel.OnBrushChanged();
            Assert.Equal(3.0, Row(panel.BrushDetails, "半径 (m)").Handle!.GetDouble(), 5);

            panel.SelectToolCommand.Execute("select"); // 選択 = ブラシ OFF
            Assert.False(viewport.TerrainBrush.Enabled);
        }

        [AvaloniaFact]
        public void LayerDetails_FollowsTargetLayer_HidesAlphaForGeneratedAndUndoes()
        {
            var state = new TerrainToolState();
            var undo = new UndoRedoHistory();
            using var panel = new TerrainToolPanelViewModel(new ViewportService(), state, new CommandRegistry(), undo);
            var paint = new TerrainEditLayer { Name = "Sculpt", Kind = TerrainEditLayerKind.Paint };
            var patches = new TerrainEditLayer { Name = "Roads", Kind = TerrainEditLayerKind.Patches };
            TerrainEditLayer? edited = null;
            state.LayerEdited += l => edited = l;

            state.Publish("T", Array.Empty<TerrainLayerInfo>(), paint);
            panel.OnStateChanged();
            Assert.True(panel.HasTargetLayer);
            Assert.Contains("不透明度", Headers(panel.LayerDetails));
            Assert.Contains("選択中のレイヤー: Sculpt", Headers(panel.LayerDetails));

            Row(panel.LayerDetails, "不透明度").Handle!.SetDouble(0.5);
            Assert.Equal(0.5f, paint.HeightAlpha);
            Assert.Same(paint, edited);
            Assert.True(undo.CanUndo); // レイヤーは地形の中身 = Undo に積む
            undo.Undo();
            Assert.Equal(1.0f, paint.HeightAlpha);

            state.Publish("T", Array.Empty<TerrainLayerInfo>(), patches);
            panel.OnStateChanged();
            Assert.DoesNotContain("不透明度", Headers(panel.LayerDetails)); // 生成物は高さの数値を持たない
        }

        [AvaloniaFact]
        public void View_Mounts_WithToolTilesLayersAndBothDetailPanels()
        {
            var state = new TerrainToolState();
            using var panel = new TerrainToolPanelViewModel(new ViewportService(), state, new CommandRegistry(), new UndoRedoHistory());
            var layer = new TerrainEditLayer { Name = "Sculpt" };
            state.Publish("T_Saddle", new[]
            {
                new TerrainLayerInfo(AssetId.FromGuid(layer.Id), "Sculpt", TerrainEditLayerKind.Paint, true, false, 1.0f, true, true, string.Empty),
            }, layer);
            panel.OnStateChanged();
            var view = new TerrainToolPanelView { DataContext = panel };
            var window = new Window { Content = view, Width = 480, Height = 900 };
            window.Show();
            window.UpdateLayout();

            List<Button> tiles = view.GetVisualDescendants().OfType<Button>().Where(b => b.Classes.Contains("tool")).ToList();
            Assert.Equal(6, tiles.Count); // 選択 / 盛る / 削る / 均す / 滑らか / 消す
            Assert.Contains(tiles, t => t.Classes.Contains("active")); // 初期 = 選択(ブラシ OFF)
            Assert.True(view.GetVisualDescendants().OfType<ZenEditor.DetailPanel.Views.DetailPanel>().Count() >= 2); // レイヤー / ブラシ(侵食は閉じた Expander の中)
            Assert.Contains(view.GetVisualDescendants().OfType<TextBlock>(), t => t.Text == "Sculpt");
        }
    }
}
