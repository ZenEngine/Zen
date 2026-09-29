using System;
using System.Collections.Generic;
using System.Linq;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Headless;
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

        /// <summary>
        /// モード(形 / 塗り / 配置)= 何に書くか。道具はモードに従い、「消す」系は反転(Invert)。モードを変えるとそのモードの
        /// 基本の道具へ移り、高さの道具は反転を戻す。塗りの書き込み先 = 属性の行(押すと選ぶ)。
        /// </summary>
        [AvaloniaFact]
        public void Modes_SelectToolsAndTargets_LikeDecimaOrder()
        {
            var viewport = new ViewportService();
            using var panel = new TerrainToolPanelViewModel(viewport, new TerrainToolState(), new CommandRegistry(), new UndoRedoHistory());
            Assert.True(panel.IsModeShape);
            Assert.True(panel.IsToolSelect);

            // ブラシ OFF でモードだけ変えても道具は選択のまま(書き込み先の一覧だけ切り替わる)。
            panel.SelectModeCommand.Execute("paint");
            Assert.True(panel.IsModePaint);
            Assert.False(viewport.TerrainBrush.Enabled);
            Assert.True(panel.ShowPaintOverlay); // 塗りモードは熱図を自動でオン

            // 塗り: 消す = 反転。
            panel.SelectToolCommand.Execute("paint-erase");
            panel.OnBrushChanged();
            Assert.True(panel.IsToolPaintErase);
            Assert.True(viewport.TerrainBrush.Invert);
            Assert.NotEqual((byte)0, viewport.TerrainBrush.Target);

            // ブラシ ON でモードを形へ → 盛る・反転は戻る。熱図は自動で出した分を戻す。
            panel.SelectModeCommand.Execute("shape");
            panel.OnBrushChanged();
            Assert.True(panel.IsModeShape);
            Assert.True(panel.IsToolRaise);
            Assert.False(viewport.TerrainBrush.Invert);
            Assert.False(panel.ShowPaintOverlay);

            // 配置: 置く / 消す。
            panel.SelectModeCommand.Execute("place");
            panel.OnBrushChanged();
            Assert.True(panel.IsModePlace);
            Assert.True(panel.IsToolPlace);
            panel.SelectToolCommand.Execute("foliage-erase");
            panel.OnBrushChanged();
            Assert.True(panel.IsToolPlaceErase);
            Assert.True(viewport.TerrainBrush.Invert);

            // 外(ツールバー等)から高さの道具に戻るとモードも追従する。
            viewport.SetTerrainBrush(viewport.TerrainBrush with { Target = 0, Mode = 3, Invert = false });
            panel.OnBrushChanged();
            Assert.True(panel.IsModeShape);
            Assert.True(panel.IsToolSmooth);

            // 塗りの書き込み先 = 属性の行。行を押すと選んだ属性になり、行の選択表示も移る。
            Assert.Equal(ZenEditor.Terrain.TerrainAttributeChoices.Choices(ZenEditor.Terrain.TerrainAttributes.Current).Count, panel.PaintTargets.Count);
            if (panel.PaintTargets.Count >= 2)
            {
                panel.PaintTargets[1].SelectCommand.Execute(null);
                Assert.Equal(1, panel.SelectedPaintAttribute);
                Assert.True(panel.PaintTargets[1].IsTarget);
                Assert.False(panel.PaintTargets[0].IsTarget);
            }
            Assert.False(panel.HasPlaceTargets); // シーン無し = 配置の書き込み先なし(案内文を出す)
        }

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

        /** 3 枚の層(EditLayers = A, B, C)を出したパネル。行は上ほど後に適用 = C, B, A。 */
        private static (TerrainToolPanelViewModel Panel, TerrainToolState State, TerrainEditLayer[] Layers) ThreeLayers()
        {
            var state = new TerrainToolState();
            var panel = new TerrainToolPanelViewModel(new ViewportService(), state, new CommandRegistry(), new UndoRedoHistory());
            var layers = new[]
            {
                new TerrainEditLayer { Name = "A" }, new TerrainEditLayer { Name = "B" }, new TerrainEditLayer { Name = "C" },
            };
            var rows = new List<TerrainLayerInfo>();
            for (int i = layers.Length - 1; i >= 0; i--)
            {
                rows.Add(new TerrainLayerInfo(AssetId.FromGuid(layers[i].Id), layers[i].Name, TerrainEditLayerKind.Paint,
                    true, false, 1.0f, i == 0, true, string.Empty));
            }
            state.Publish("T", rows, layers[0]);
            panel.OnStateChanged();
            return (panel, state, layers);
        }

        [AvaloniaFact]
        public void LayerRow_InlineRename_CommitsThroughState_AndCancelDoesNot()
        {
            var (panel, state, layers) = ThreeLayers();
            using var _ = panel;
            var requests = new List<(AssetId, string)>();
            state.RenameLayerRequested += (id, name) => requests.Add((id, name));

            panel.BeginRenameTarget(); // F2 = 編集中のレイヤー(A = 最下段の行)
            TerrainLayerRowViewModel row = panel.Layers[2];
            Assert.True(row.IsEditing);
            Assert.Equal("A", row.EditingName);
            row.EditingName = "  Cliffs ";
            row.CommitRename();
            row.CommitRename(); // Enter とフォーカスアウトの二重発火 = 1 回
            Assert.False(row.IsEditing);
            Assert.Equal(new[] { (AssetId.FromGuid(layers[0].Id), "Cliffs") }, requests);

            TerrainLayerRowViewModel other = panel.Layers[0];
            other.BeginRename();
            other.EditingName = "Nope";
            other.CancelRename(); // Esc
            other.BeginRename();
            other.EditingName = "C"; // 変化なし
            other.CommitRename();
            Assert.Single(requests);
        }

        [AvaloniaFact]
        public void DragDropGap_MapsDisplayRowsToEditLayerIndices()
        {
            var (panel, state, layers) = ThreeLayers();
            using var _ = panel;
            var moves = new List<(AssetId, int)>();
            state.MoveLayerToRequested += (id, index) => moves.Add((id, index));

            // 行 = [C, B, A]。A(最下段)を先頭の行の上へ = 最後に適用 = EditLayers の末尾(2)。
            Assert.True(panel.MoveLayerToGap(panel.Layers[2], 0));
            // C(先頭の行)を最後の行の下へ = 最初に適用 = EditLayers の 0。
            Assert.True(panel.MoveLayerToGap(panel.Layers[0], 3));
            // B を自分の上下のすき間へ = 動かない。
            Assert.False(panel.MoveLayerToGap(panel.Layers[1], 1));
            Assert.False(panel.MoveLayerToGap(panel.Layers[1], 2));
            Assert.Equal(new[] { (AssetId.FromGuid(layers[0].Id), 2), (AssetId.FromGuid(layers[2].Id), 0) }, moves);
        }

        [AvaloniaFact]
        public void LayerContextMenu_ActsOnClickedRow_AndF2IsScopedToLayerList()
        {
            var (panel, state, layers) = ThreeLayers();
            using var _ = panel;
            var commands = new CommandRegistry();
            var keymap = new Keymap();
            var menus = new MenuService(commands, keymap);
            new ZenEditor.App.Plugins.Contributions.TerrainLayerCommandsContribution(commands, keymap, menus, state, new ViewportService())
                .Contribute();
            var ops = new List<(AssetId, TerrainLayerOp)>();
            state.LayerOpRequested += (id, op, _) => ops.Add((id, op));

            TerrainLayerRowViewModel rowC = panel.Layers[0];
            var onRow = new CommandContext { Source = rowC };
            List<string> labels = menus.Build(ZenEditor.App.Plugins.Contributions.TerrainLayerCommandsContribution.ContextMenuId, onRow)
                .Where(n => !n.IsSeparator).Select(n => n.Label).ToList();
            Assert.Contains("Rename", labels);
            Assert.Contains("Delete", labels);
            Assert.Contains("Move Up", labels);

            Assert.True(commands.TryInvoke("TerrainLayer.ToggleLock", onRow)); // 右クリックした行(C)が対象
            Assert.Equal(new[] { (AssetId.FromGuid(layers[2].Id), TerrainLayerOp.ToggleLock) }, ops);
            Assert.True(commands.TryInvoke("TerrainLayer.Rename", onRow));
            Assert.True(rowC.IsEditing);

            var inList = new CommandContext
            {
                Source = panel,
                Keys = new ContextSnapshot(new Dictionary<string, object?> { [InputScope.FocusedPanelKey] = "TerrainLayers" }),
            };
            Assert.Equal("TerrainLayer.Rename", keymap.Resolve(new KeyChord(ModKeys.None, "F2"), inList));
            var elsewhere = new CommandContext
            {
                Keys = new ContextSnapshot(new Dictionary<string, object?> { [InputScope.FocusedPanelKey] = "Outliner" }),
            };
            Assert.NotEqual("TerrainLayer.Rename", keymap.Resolve(new KeyChord(ModKeys.None, "F2"), elsewhere));
        }

        /** 行 i(表示順)の中心(窓の座標)。名前の列(目・錠の右)を押す。 */
        private static Avalonia.Point RowPoint(ItemsControl list, Window window, int i, double yFraction = 0.5)
        {
            var container = (Control)list.ContainerFromIndex(i)!;
            return container.TranslatePoint(new Avalonia.Point(container.Bounds.Width * 0.6, container.Bounds.Height * yFraction), window)!.Value;
        }

        [AvaloniaFact]
        public void View_DragRow_ReordersToDropGap_ClickDoesNot_RightClickSelects()
        {
            var (panel, state, layers) = ThreeLayers();
            using var _ = panel;
            var moves = new List<(AssetId, int)>();
            var selects = new List<AssetId>();
            state.MoveLayerToRequested += (id, index) => moves.Add((id, index));
            state.SelectLayerRequested += id => selects.Add(id);
            var view = new TerrainToolPanelView { DataContext = panel };
            var window = new Window { Content = view, Width = 480, Height = 900 };
            window.Show();
            window.UpdateLayout();
            ItemsControl list = view.GetVisualDescendants().OfType<ItemsControl>().First(c => c.Name == "LayerList");
            Assert.Equal(3, list.ItemCount);

            // クリック(動かさない)= 並べ替えない・行を選ぶ。
            window.MouseDown(RowPoint(list, window, 1), Avalonia.Input.MouseButton.Left);
            window.MouseUp(RowPoint(list, window, 1), Avalonia.Input.MouseButton.Left);
            Assert.Empty(moves);
            Assert.Contains(AssetId.FromGuid(layers[1].Id), selects);

            // C(先頭の行)をつかんで最後の行の下半分へ = 最初に適用(EditLayers の 0)。
            window.MouseDown(RowPoint(list, window, 0), Avalonia.Input.MouseButton.Left);
            window.MouseMove(RowPoint(list, window, 1));
            window.MouseMove(RowPoint(list, window, 2, 0.9));
            window.MouseUp(RowPoint(list, window, 2, 0.9), Avalonia.Input.MouseButton.Left);
            Assert.Equal(new[] { (AssetId.FromGuid(layers[2].Id), 0) }, moves);

            // 右クリック = その行を選ぶ(メニューの対象)。
            selects.Clear();
            window.MouseDown(RowPoint(list, window, 0), Avalonia.Input.MouseButton.Right);
            window.MouseUp(RowPoint(list, window, 0), Avalonia.Input.MouseButton.Right);
            Assert.Contains(AssetId.FromGuid(layers[2].Id), selects);

            // その場編集: 行の名前ボタンが隠れて編集欄が出る。
            panel.Layers[0].BeginRename();
            window.UpdateLayout();
            Assert.Contains(view.GetVisualDescendants().OfType<ZenEditor.Controls.InlineEditTextBox>(), t => t.IsEffectivelyVisible && t.Text == "C");
        }

        [AvaloniaFact]
        public void LayerDetails_DoesNotShowNameVisibleOrLock_TheyAreInTheRow()
        {
            // 名前(その場編集)・表示・ロック(行のアイコン)は一覧で操作する = 詳細に二重に出さない。
            var (panel, _, _) = ThreeLayers();
            using var _ = panel;
            Assert.Contains("不透明度", Headers(panel.LayerDetails));
            Assert.DoesNotContain("名前", Headers(panel.LayerDetails));
            Assert.DoesNotContain("表示", Headers(panel.LayerDetails));
            Assert.DoesNotContain("ロック", Headers(panel.LayerDetails));
        }

        /// <summary>
        /// 値だけの変化(不透明度のドラッグは毎回ブラシ状態の更新 → 一覧の配り直しを起こす)では詳細の行を作り直さない
        /// = ドラッグ中の数値欄が消えない(以前はここで作り直してドラッグが途中で止まった)。名前が変わったときだけ組み直す。
        /// </summary>
        [AvaloniaFact]
        public void LayerDetails_ValueOnlyChangesKeepTheRows_RenameRebuildsTheHeading()
        {
            var (panel, state, layers) = ThreeLayers();
            using var _ = panel;
            DetailRow alpha = Row(panel.LayerDetails, "不透明度");
            Control editor = alpha.Editor!;

            alpha.Handle!.SetDouble(0.25); // ドラッグ中の 1 歩
            state.Publish("T", state.Layers, layers[0]); // 書き込み先の更新 → 一覧の配り直し
            panel.OnStateChanged();
            Assert.Same(alpha, Row(panel.LayerDetails, "不透明度")); // 行も
            Assert.Same(editor, alpha.Editor);                       // 編集欄もそのまま

            layers[0].HeightAlpha = 0.75f; // Undo など外からの値の変化は読み直す
            state.Publish("T", state.Layers, layers[0]);
            panel.OnStateChanged();
            Assert.Equal(0.75, Assert.IsType<ZenEditor.Controls.NumericBox>(alpha.Editor).Value, 3);

            layers[0].Name = "Renamed";
            state.Publish("T", state.Layers, layers[0]);
            panel.OnStateChanged();
            Assert.Contains("選択中のレイヤー: Renamed", Headers(panel.LayerDetails));
        }

        /// <summary>
        /// 属性 / マテリアルのスタック(§13.20): 塗りモードで、選んだ属性の行(ボリューム → 手描き)を高さのレイヤー行と同じ部品
        /// (目 = ToggleButton.eye・錠・種類・名前)で出す。目を押すと行のキーで要求が出る。生成物の錠は押せない。
        /// </summary>
        [AvaloniaFact]
        public void View_PaintMode_ShowsAttributeStackRows_WithSameRowParts()
        {
            var state = new TerrainToolState();
            using var panel = new TerrainToolPanelViewModel(new ViewportService(), state, new CommandRegistry(), new UndoRedoHistory());
            var asset = new TerrainAsset();
            asset.Patches.Add(new TerrainPatch { PaintSlot = 0 });
            var attribute = new ZenEditor.Terrain.TerrainAttribute { Name = "Density", Slot = 0 };
            int paintIndex = ZenEditor.Terrain.TerrainLayerStacks.EnsurePaintRow(asset, attribute.Id, out _);
            TerrainFieldRow paintRowModel = asset.FieldRows[paintIndex];
            state.PublishStacks(new[] { (IReadOnlyList<ZenEditor.Terrain.TerrainStackRow>)ZenEditor.Terrain.TerrainLayerStacks.BuildAttributeStack(asset, attribute) },
                ZenEditor.Terrain.TerrainLayerStacks.BuildMaterialStack(asset));
            panel.OnStateChanged();
            var requests = new List<(string, ZenEditor.Terrain.TerrainStackToggle)>();
            state.StackToggleRequested += (key, what) => requests.Add((key, what));
            var view = new TerrainToolPanelView { DataContext = panel };
            var window = new Window { Content = view, Width = 480, Height = 900 };
            window.Show();
            panel.SelectModeCommand.Execute("paint");
            window.UpdateLayout();

            Assert.Equal(new[] { "ボリューム", "手描き" }, panel.AttributeStackRows.Select(r => r.Name));
            Assert.Equal("レイヤー: Density", panel.AttributeStackTitle);
            Assert.True(panel.AttributeStackRows[0].IsGenerated);
            Assert.True(panel.AttributeStackRows[1].IsTarget);
            Assert.Single(panel.MaterialStackRows); // 編集層なし = 取り込み ID マップだけ
            TextBlock volumes = view.GetVisualDescendants().OfType<TextBlock>().First(t => t.Text == "ボリューム" && t.IsEffectivelyVisible);
            Grid row = volumes.GetVisualAncestors().OfType<Grid>().First(g => g.Classes.Contains("outlinerRow"));
            Assert.True(row.GetVisualDescendants().OfType<Avalonia.Controls.Primitives.ToggleButton>().Single(b => b.Classes.Contains("eye")).IsEffectivelyVisible);
            Button lockButton = row.GetVisualDescendants().OfType<Button>().Single(b => b.Classes.Contains("lock"));
            Assert.False(lockButton.IsEffectivelyEnabled); // 生成物は常に手で描けない
            panel.AttributeStackRows[1].ToggleVisibleCommand.Execute(null);
            Assert.Equal(new[] { (ZenEditor.Terrain.TerrainLayerStacks.RowKey(paintRowModel.Id), ZenEditor.Terrain.TerrainStackToggle.Visible) }, requests);

            // 状態が更新されたら同じ行を使い回して表示を追従(目を押すたびに行を作り直さない)。
            TerrainStackRowViewModel paintRow = panel.AttributeStackRows[1];
            paintRowModel.Visible = false;
            state.PublishStacks(new[] { (IReadOnlyList<ZenEditor.Terrain.TerrainStackRow>)ZenEditor.Terrain.TerrainLayerStacks.BuildAttributeStack(asset, attribute) },
                ZenEditor.Terrain.TerrainLayerStacks.BuildMaterialStack(asset));
            panel.OnStateChanged();
            Assert.Same(paintRow, panel.AttributeStackRows[1]);
            Assert.True(paintRow.IsHidden);
            Assert.True(paintRow.IsBlockedTarget);
        }

        /// <summary>
        /// Field の行(TerrainFields.md §3): 行を押す = 選ぶ(詳細パネルに参照元と範囲)。+ / ↑ / 消す は選んだ属性・行への要求になる。
        /// 「修正を消す」道具 = ブラシの PaintRestore。
        /// </summary>
        [AvaloniaFact]
        public void FieldRows_SelectShowsDetails_AndOpsRequestThroughState()
        {
            ZenEditor.Terrain.TerrainAttributes.Override(ZenEditor.Terrain.TerrainAttributeTable.CreateDefault());
            try
            {
                var state = new TerrainToolState();
                var viewport = new ViewportService();
                using var panel = new TerrainToolPanelViewModel(viewport, state, new CommandRegistry(), new UndoRedoHistory());
                ZenEditor.Terrain.TerrainAttribute density = ZenEditor.Terrain.TerrainAttributes.Current.Attributes[0];
                var asset = new TerrainAsset();
                var reference = new TerrainFieldRow
                {
                    FieldId = density.Id, Kind = TerrainFieldRowKind.Reference, Source = ZenEditor.Terrain.TerrainFieldSources.Slope, InMin = 30, InMax = 45, Name = "急斜面",
                };
                asset.InsertFieldRow(-1, reference);
                state.PublishStacks(new[] { (IReadOnlyList<ZenEditor.Terrain.TerrainStackRow>)ZenEditor.Terrain.TerrainLayerStacks.BuildAttributeStack(asset, density) },
                    ZenEditor.Terrain.TerrainLayerStacks.BuildMaterialStack(asset));
                panel.OnStateChanged();
                var ops = new List<(TerrainFieldRowOp Op, Guid Field, Guid Row, string? Source)>();
                state.FieldRowOpRequested += (op, field, row, source) => ops.Add((op, field, row, source));

                Assert.False(panel.HasSelectedFieldRow);
                TerrainStackRowViewModel row = Assert.Single(panel.AttributeStackRows);
                row.SelectCommand.Execute(null);
                Assert.True(row.IsSelected);
                Assert.True(panel.HasSelectedFieldRow);
                Assert.Contains("選択中の行: 急斜面", Headers(panel.FieldRowDetails));
                Assert.Contains("入力 最大", Headers(panel.FieldRowDetails));

                panel.AddFieldRowCommand.Execute("height");
                panel.MoveFieldRowUpCommand.Execute(null);
                panel.DeleteFieldRowCommand.Execute(null);
                Assert.Equal(new (TerrainFieldRowOp, Guid, Guid, string?)[]
                {
                    (TerrainFieldRowOp.AddReference, density.Id, Guid.Empty, ZenEditor.Terrain.TerrainFieldSources.Height),
                    (TerrainFieldRowOp.MoveUp, density.Id, reference.Id, null),
                    (TerrainFieldRowOp.Delete, density.Id, reference.Id, null),
                }, ops);

                panel.SelectToolCommand.Execute("paint-restore");
                Assert.True(viewport.TerrainBrush.PaintRestore);
                panel.OnBrushChanged();
                Assert.True(panel.IsToolPaintRestore);
                Assert.False(panel.IsToolPaintAdd);
                panel.SelectToolCommand.Execute("paint");
                Assert.False(viewport.TerrainBrush.PaintRestore);
            }
            finally
            {
                ZenEditor.Terrain.TerrainAttributes.Override(null);
            }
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

            // 道具はモードの分だけ見える(既定 = 形: 選択 / 盛る / 削る / 均す / 滑らか / 消す)。塗り・配置の道具は隠れている。
            List<Button> tiles = view.GetVisualDescendants().OfType<Button>().Where(b => b.Classes.Contains("tool") && b.IsEffectivelyVisible).ToList();
            Assert.Equal(6, tiles.Count);
            Assert.Contains(tiles, t => t.Classes.Contains("active")); // 初期 = 選択(ブラシ OFF)
            Assert.Equal(3, view.GetVisualDescendants().OfType<Button>().Count(b => b.Classes.Contains("mode"))); // 形 / 塗り / 配置
            panel.SelectModeCommand.Execute("paint");
            window.UpdateLayout();
            List<Button> paintTiles = view.GetVisualDescendants().OfType<Button>().Where(b => b.Classes.Contains("tool") && b.IsEffectivelyVisible).ToList();
            Assert.Equal(4, paintTiles.Count); // 選択 / 塗る / 消す / 修正を消す
            Assert.Contains(view.GetVisualDescendants().OfType<TextBlock>(), t => t.Text == "塗る" && t.IsEffectivelyVisible);
            panel.SelectModeCommand.Execute("shape");
            window.UpdateLayout();
            Assert.False(panel.IsToolPaint);
            Assert.True(view.GetVisualDescendants().OfType<ZenEditor.DetailPanel.Views.DetailPanel>().Count() >= 2); // レイヤー / ブラシ(侵食は閉じた Expander の中)
            Assert.Contains(view.GetVisualDescendants().OfType<TextBlock>(), t => t.Text == "Sculpt");
        }
    }
}
