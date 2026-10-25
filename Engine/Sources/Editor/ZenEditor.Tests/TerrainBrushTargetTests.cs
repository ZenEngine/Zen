using System;
using System.Collections.Generic;
using System.Linq;
using System.Threading;
using System.Threading.Tasks;
using Xunit;
using ZenEditor.App.Plugins.Contributions;
using ZenEditor.App.Viewport;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.Ipc;
using ZenEditor.UI;
using ZenEditor.UndoRedo;

namespace ZenEditor.Tests
{
    /// <summary>
    /// 地形ブラシの書き込み先(Docs/Design/ProceduralLandscape.md §8.2 (b)(d))。選択はエディタの状態で適用時に決め直さない・
    /// 書き戻しはランタイムが返したセッションの層 id へ・層を自動作成しない。
    /// </summary>
    public sealed class TerrainBrushTargetTests
    {
        private const int Samples = 257;

        private static TerrainAsset NewTerrain()
        {
            var terrain = new TerrainAsset { SourceWidth = Samples, SourceHeight = Samples };
            terrain.SetAssetId(AssetId.New());
            return terrain;
        }

        [Fact]
        public void Resolve_KeepsSelectedPaintLayerEvenWhenNotWritable()
        {
            TerrainAsset terrain = NewTerrain();
            TerrainEditLayer a = terrain.AddPaintLayer("A")!;
            TerrainEditLayer b = terrain.AddPaintLayer("B")!;
            b.Locked = true;

            TerrainBrushTarget target = TerrainBrushTargeting.Resolve(terrain, b.Id);

            // 書けないからといって A へ黙って切り替えない。
            Assert.Same(b, target.Layer);
            Assert.Equal(TerrainBrushBlockReason.Locked, target.Reason);
            Assert.False(target.CanWrite);
            Assert.NotSame(a, target.Layer);
        }

        [Fact]
        public void Resolve_WithoutSelection_PicksFirstWritablePaintLayer()
        {
            TerrainAsset terrain = NewTerrain();
            terrain.AddProceduralLayer("Erosion");
            TerrainEditLayer hidden = terrain.AddPaintLayer("Hidden")!;
            hidden.Visible = false;
            TerrainEditLayer ok = terrain.AddPaintLayer("Ok")!;

            TerrainBrushTarget target = TerrainBrushTargeting.Resolve(terrain, Guid.Empty);

            Assert.Same(ok, target.Layer);
            Assert.True(target.CanWrite);
        }

        [Fact]
        public void Resolve_DeletedSelectionFallsBack_NonPaintSelectionIsKept()
        {
            TerrainAsset terrain = NewTerrain();
            TerrainEditLayer erosion = terrain.AddProceduralLayer("Erosion")!;
            TerrainEditLayer paint = terrain.AddPaintLayer("Paint")!;

            Assert.Same(paint, TerrainBrushTargeting.Resolve(terrain, Guid.NewGuid()).Layer);
            // Paint 以外を選んでいたら、それを保って「描けない」理由を返す(黙って別の層へ移らない)。
            TerrainBrushTarget onErosion = TerrainBrushTargeting.Resolve(terrain, erosion.Id);
            Assert.Same(erosion, onErosion.Layer);
            Assert.Equal(TerrainBrushBlockReason.NotPaint, onErosion.Reason);
        }

        [Fact]
        public void Resolve_OnlyUnwritablePaintLayers_ReturnsFirstWithReason()
        {
            TerrainAsset terrain = NewTerrain();
            TerrainEditLayer zero = terrain.AddPaintLayer("Zero")!;
            zero.HeightAlpha = 0.0f;
            TerrainEditLayer locked = terrain.AddPaintLayer("Locked")!;
            locked.Locked = true;

            TerrainBrushTarget target = TerrainBrushTargeting.Resolve(terrain, Guid.Empty);

            Assert.Same(zero, target.Layer);
            Assert.Equal(TerrainBrushBlockReason.ZeroHeightAlpha, target.Reason);
        }

        [Fact]
        public void Resolve_NoPaintLayer_ReturnsNoLayer()
        {
            TerrainAsset terrain = NewTerrain();
            terrain.AddProceduralLayer("Erosion");

            TerrainBrushTarget target = TerrainBrushTargeting.Resolve(terrain, Guid.Empty);

            Assert.Null(target.Layer);
            Assert.Equal(TerrainBrushBlockReason.NoPaintLayer, target.Reason);
            Assert.False(target.CanWrite);
            Assert.Contains("描けるレイヤーがありません", TerrainBrushTargeting.Describe(target));
        }

        [Fact]
        public void UniqueLayerName_AppendsNumberOnCollision()
        {
            TerrainAsset terrain = NewTerrain();
            Assert.Equal("Sculpt", TerrainBrushTargeting.UniqueLayerName(terrain, "Sculpt"));
            terrain.AddPaintLayer("Sculpt");
            terrain.AddPaintLayer("Sculpt 2");
            Assert.Equal("Sculpt 3", TerrainBrushTargeting.UniqueLayerName(terrain, "Sculpt"));
        }

        [Fact]
        public void AssetId_GuidRoundTrip()
        {
            Guid guid = Guid.NewGuid();
            AssetId id = AssetId.FromGuid(guid);
            Assert.Equal(guid, id.ToGuid());
            Assert.Equal(guid.ToString(), id.ToString());
            Assert.Equal(Guid.Empty, AssetId.Empty.ToGuid());
        }

        // ---- 書き戻し(TerrainEditContribution.ApplyStroke)----

        private sealed class Harness
        {
            public readonly TerrainAsset Terrain = NewTerrain();
            public readonly ViewportService Viewport = new();
            public readonly UndoRedoHistory Undo = new();
            public readonly TerrainEditContribution Contribution;
            /** パネルの表示状態(渡したときだけ。null = パネル無し)。 */
            public readonly TerrainToolState? State;

            public Harness(TerrainToolState? state = null)
            {
                State = state;
                Contribution = new TerrainEditContribution(new RuntimeChannel(), Viewport, new NullAssets(), Undo, new LogService(),
                    toolState: state);
            }

            /** セクタ (0,0) の全サンプルが value の差分。 */
            public static List<TerrainEditContribution.PendingSector> Sector(short value)
            {
                byte[] delta = new byte[Samples * Samples * 2];
                for (int i = 0; i < Samples * Samples; i++)
                {
                    BitConverter.TryWriteBytes(delta.AsSpan(i * 2, 2), value);
                }
                return new List<TerrainEditContribution.PendingSector> { new(0, 0, delta) };
            }

            public short SampleOf(TerrainEditLayer layer)
            {
                int index = Terrain.EditLayers.IndexOf(layer);
                byte[] field = Terrain.EditLayerHeightDeltas[index]?.Load() ?? Array.Empty<byte>();
                return field.Length == 0 ? (short)0 : BitConverter.ToInt16(field, (100 * Samples + 100) * 2);
            }
        }

        [Fact]
        public void ApplyStroke_WritesToSessionLayerNotCurrentSelection()
        {
            var h = new Harness();
            TerrainEditLayer a = h.Terrain.AddPaintLayer("A")!;
            TerrainEditLayer b = h.Terrain.AddPaintLayer("B")!;
            // 受信待ちの間に選択が B へ変わった。
            h.Viewport.SetTerrainBrush(h.Viewport.TerrainBrush with { LayerId = AssetId.FromGuid(b.Id) });

            h.Contribution.ApplyStroke(h.Terrain, 1, AssetId.FromGuid(a.Id), Harness.Sector(42));

            Assert.Equal(42, h.SampleOf(a));
            Assert.Equal(0, h.SampleOf(b));
            Assert.True(h.Undo.CanUndo);
            h.Undo.Undo();
            Assert.Equal(0, h.SampleOf(a));
        }

        [Fact]
        public void ApplyStroke_UnknownLayer_IsDiscardedWithoutCreatingLayer()
        {
            var h = new Harness();

            h.Contribution.ApplyStroke(h.Terrain, 1, AssetId.New(), Harness.Sector(7));

            Assert.Empty(h.Terrain.EditLayers); // 旧実装は "Sculpt" を自動作成していた
            Assert.False(h.Undo.CanUndo);
        }

        [Fact]
        public void ApplyStroke_LayerLockedAfterStrokeStarted_IsStillApplied()
        {
            var h = new Harness();
            TerrainEditLayer a = h.Terrain.AddPaintLayer("A")!;
            a.Locked = true; // ストローク開始後にロックされた(ロックはそれ以降に効く)

            h.Contribution.ApplyStroke(h.Terrain, 1, AssetId.FromGuid(a.Id), Harness.Sector(-5));

            Assert.Equal(-5, h.SampleOf(a));
        }

        [Fact]
        public void ApplyStroke_LayerWithoutBulkSlot_PadsAndWrites()
        {
            var h = new Harness();
            TerrainEditLayer a = h.Terrain.AddPaintLayer("A")!;
            // アセットの詳細パネルで足した層: EditLayers だけ伸びて bulk 配列は短いまま(遅延確保)。
            var b = new TerrainEditLayer { Name = "B", Kind = TerrainEditLayerKind.Paint };
            h.Terrain.EditLayers.Add(b);
            Assert.Single(h.Terrain.EditLayerHeightDeltas);

            h.Contribution.ApplyStroke(h.Terrain, 1, AssetId.FromGuid(b.Id), Harness.Sector(9));

            Assert.Equal(2, h.Terrain.EditLayerHeightDeltas.Count);
            Assert.Equal(9, h.SampleOf(b));
            Assert.Equal(0, h.SampleOf(a));
            Assert.True(h.Undo.CanUndo);
            h.Undo.Undo();
            Assert.Equal(0, h.SampleOf(b));
        }

        [Fact]
        public void AttachTerrain_CopiesTargetLayerIntoBrushState()
        {
            var h = new Harness();
            TerrainEditLayer a = h.Terrain.AddPaintLayer("A")!;
            a.HeightAlpha = 0.5f;
            a.HeightUnit = 0.02f;

            h.Contribution.AttachTerrain(h.Terrain);

            ViewportService.TerrainBrushState brush = h.Viewport.TerrainBrush;
            Assert.Equal(AssetId.FromGuid(a.Id), brush.LayerId);
            Assert.True(brush.CanWrite);
            Assert.Equal(0.5f, brush.HeightAlpha);
            Assert.Equal(0.02f, brush.HeightUnit);
            Assert.Equal("編集中: A", h.Viewport.TerrainBrushTarget.Text);
            Assert.False(h.Viewport.TerrainBrushTarget.CanAddLayer);
        }

        [Fact]
        public void AttachTerrain_WithoutPaintLayer_OffersAddLayer()
        {
            var h = new Harness();
            h.Terrain.AddProceduralLayer("Erosion");

            h.Contribution.AttachTerrain(h.Terrain);

            Assert.False(h.Viewport.TerrainBrush.LayerId.IsValid);
            Assert.False(h.Viewport.TerrainBrush.CanWrite);
            Assert.True(h.Viewport.TerrainBrushTarget.CanAddLayer);
        }

        [Fact]
        public void SelectNextPaintLayer_CyclesAndKeepsUnwritableSelection()
        {
            var h = new Harness();
            TerrainEditLayer a = h.Terrain.AddPaintLayer("A")!;
            h.Terrain.AddProceduralLayer("Erosion");
            TerrainEditLayer b = h.Terrain.AddPaintLayer("B")!;
            b.Locked = true;
            h.Contribution.AttachTerrain(h.Terrain);
            Assert.Equal(AssetId.FromGuid(a.Id), h.Viewport.TerrainBrush.LayerId);

            h.Contribution.SelectNextPaintLayer();

            // ロック中の B でも選べる(書けない理由を出し、A へ戻さない)。
            Assert.Equal(AssetId.FromGuid(b.Id), h.Viewport.TerrainBrush.LayerId);
            Assert.False(h.Viewport.TerrainBrush.CanWrite);
            h.Contribution.RefreshTarget();
            Assert.Equal(AssetId.FromGuid(b.Id), h.Viewport.TerrainBrush.LayerId);

            h.Contribution.SelectNextPaintLayer();
            Assert.Equal(AssetId.FromGuid(a.Id), h.Viewport.TerrainBrush.LayerId);
            Assert.True(h.Viewport.TerrainBrush.CanWrite);
        }

        [Fact]
        public void ToggleTargetLayerLockCommand_UpdatesCanWriteAndUndoes()
        {
            var commands = new CommandRegistry();
            var terrain = NewTerrain();
            var viewport = new ViewportService();
            var undo = new UndoRedoHistory();
            var contribution = new TerrainEditContribution(new RuntimeChannel(), viewport, new NullAssets(), undo, new LogService(), commands);
            contribution.Contribute();
            TerrainEditLayer a = terrain.AddPaintLayer("A")!;
            contribution.AttachTerrain(terrain);
            Assert.True(viewport.TerrainBrush.CanWrite);

            Assert.True(commands.TryInvoke("Terrain.ToggleTargetLayerLock", new CommandContext()));
            Assert.True(a.Locked);
            Assert.False(viewport.TerrainBrush.CanWrite);
            Assert.Contains("ロック中", viewport.TerrainBrushTarget.Text);

            undo.Undo();
            Assert.False(a.Locked);
            Assert.True(viewport.TerrainBrush.CanWrite);
        }

        // ---- 段階 2: セッション外の層の base 補正(§8.2 (e))/ Terrain パネル(§8.2 (g))----

        private static List<(uint Session, uint Sx, uint Sz, float[] Offsets)> RecordAdjusts(ViewportService viewport)
        {
            var sent = new List<(uint, uint, uint, float[])>();
            viewport.TerrainBaseAdjustSent = (session, sx, sz, offsets) => sent.Add((session, sx, sz, offsets));
            return sent;
        }

        [Fact]
        public void UndoOfOtherLayer_SendsBaseAdjustOfItsContribution()
        {
            var h = new Harness();
            TerrainEditLayer a = h.Terrain.AddPaintLayer("A")!;
            a.HeightAlpha = 0.5f;
            a.HeightUnit = 0.02f;
            TerrainEditLayer b = h.Terrain.AddPaintLayer("B")!;
            List<(uint Session, uint Sx, uint Sz, float[] Offsets)> sent = RecordAdjusts(h.Viewport);
            h.Contribution.ApplyStroke(h.Terrain, 1, AssetId.FromGuid(a.Id), Harness.Sector(40));
            h.Contribution.BeginSession(7, AssetId.FromGuid(b.Id)); // その後セッションは B へ張り直された

            h.Undo.Undo();

            // A の寄与 0.5 × 0.02 × (0 − 40) = −0.4 m を base へ。
            var adjust = Assert.Single(sent);
            Assert.Equal(7u, adjust.Session);
            Assert.Equal((0u, 0u), (adjust.Sx, adjust.Sz));
            Assert.All(adjust.Offsets, v => Assert.Equal(-0.4f, v, 5));
            Assert.Equal(0, h.SampleOf(a));

            h.Undo.Redo();
            Assert.Equal(2, sent.Count);
            Assert.All(sent[1].Offsets, v => Assert.Equal(0.4f, v, 5));
        }

        [Fact]
        public void UndoOfHiddenOrSessionLayer_SendsNoBaseAdjust()
        {
            var h = new Harness();
            TerrainEditLayer a = h.Terrain.AddPaintLayer("A")!;
            TerrainEditLayer b = h.Terrain.AddPaintLayer("B")!;
            List<(uint Session, uint Sx, uint Sz, float[] Offsets)> sent = RecordAdjusts(h.Viewport);
            h.Contribution.ApplyStroke(h.Terrain, 1, AssetId.FromGuid(a.Id), Harness.Sector(40));
            h.Contribution.ApplyStroke(h.Terrain, 2, AssetId.FromGuid(b.Id), Harness.Sector(9));
            h.Contribution.BeginSession(3, AssetId.FromGuid(b.Id));

            h.Undo.Undo(); // B = セッションの層 → 差分の上書き(base 補正ではない)
            Assert.Empty(sent);
            a.Visible = false;
            h.Undo.Undo(); // A = 非表示 → cooked に寄与していないので表示は変わらない
            Assert.Empty(sent);
            Assert.Equal(0, h.SampleOf(a));
        }

        [Fact]
        public void BuildSectorOffsets_ClampsBeyondRectLikeSectorAssembly()
        {
            // 2×2 矩形(ソース端)。矩形外の列/行は端の値を複製する。
            byte[] before = new byte[2 * 2 * 2];
            byte[] after = new byte[2 * 2 * 2];
            BitConverter.TryWriteBytes(after.AsSpan(0, 2), (short)10); // (0,0)
            BitConverter.TryWriteBytes(after.AsSpan(6, 2), (short)-20); // (1,1)
            float[] offsets = TerrainBaseAdjust.BuildSectorOffsets(before, after, 2, 2, 0.01f);
            Assert.Equal(TerrainBaseAdjust.SectorSamples * TerrainBaseAdjust.SectorSamples, offsets.Length);
            Assert.Equal(0.1f, offsets[0], 5);
            Assert.Equal(-0.2f, offsets[1 * 257 + 1], 5);
            Assert.Equal(-0.2f, offsets[256 * 257 + 256], 5); // 右下の外 = (1,1) の複製
            Assert.Equal(0.0f, offsets[0 * 257 + 200], 5);    // 上端の外 = (0,1) の複製
            Assert.False(TerrainBaseAdjust.IsZero(offsets));
        }

        [Fact]
        public void RefreshTarget_PublishesLayersToTerrainPanelState()
        {
            var state = new TerrainToolState();
            var viewport = new ViewportService();
            var terrain = NewTerrain();
            var contribution = new TerrainEditContribution(new RuntimeChannel(), viewport, new NullAssets(), new UndoRedoHistory(), new LogService(),
                toolState: state);
            TerrainEditLayer paint = terrain.AddPaintLayer("Sculpt")!;
            TerrainEditLayer erosion = terrain.AddProceduralLayer("Erosion")!;
            TerrainEditLayer locked = terrain.AddPaintLayer("Locked")!;
            locked.Locked = true;

            contribution.AttachTerrain(terrain);

            // 行は上ほど後に適用(EditLayers の逆順): Locked / Erosion / Sculpt。
            Assert.Equal(3, state.Layers.Count);
            Assert.Equal(AssetId.FromGuid(locked.Id), state.Layers[0].Id);
            Assert.True(state.Layers[2].IsTarget);
            Assert.True(state.Layers[2].Selectable);
            Assert.True(state.Layers[1].Selectable); // 生成物も選べる(描けない理由を出す)
            Assert.Equal("生成物(手描き不可)", state.Layers[1].Status);
            Assert.Equal("ロック中", state.Layers[0].Status);

            contribution.SelectLayer(AssetId.FromGuid(locked.Id));
            Assert.True(state.Layers[0].IsTarget);
            Assert.False(viewport.TerrainBrush.CanWrite);
            contribution.SelectLayer(AssetId.FromGuid(erosion.Id)); // Paint 以外も選べる(描けない)
            Assert.Equal(AssetId.FromGuid(erosion.Id), viewport.TerrainBrush.LayerId);
            Assert.False(viewport.TerrainBrush.CanWrite);
            Assert.Equal(AssetId.FromGuid(paint.Id), state.Layers[2].Id);
        }

        [Fact]
        public void DockFactory_WithTerrainViewModel_PutsTerrainPanelNextToDetails()
        {
            var factory = new ZenEditor.App.Docking.DockFactory(
                new ZenEditor.UI.Panes.DelegatePaneFactory<object>(() => new object()),
                new ZenEditor.UI.Panes.DelegatePaneFactory<object>(() => new object()),
                new object(), new object(), new object(), new object(), terrainVm: new object());
            Dock.Model.Core.IDock root = factory.CreateLayout();
            factory.InitLayout(root);
            static IEnumerable<Dock.Model.Core.IDockable> All(Dock.Model.Core.IDockable d)
            {
                yield return d;
                if (d is Dock.Model.Core.IDock dock && dock.VisibleDockables != null)
                {
                    foreach (Dock.Model.Core.IDockable c in dock.VisibleDockables)
                    {
                        foreach (Dock.Model.Core.IDockable x in All(c)) { yield return x; }
                    }
                }
            }
            Dock.Model.Core.IDockable terrainTool = Assert.Single(All(root), d => d.Id == "TerrainTool");
            Assert.Equal("DetailDock", terrainTool.Owner?.Id);
            Assert.Contains(ZenEditor.App.Docking.DockFactory.PanelIds, p => p.Id == "TerrainTool");
        }

        // ---- 段階 3: 層の可視・alpha・ロック・並べ替え(寄与の差を base 補正で表示へ)----

        /** 層 A(差分 40)と B を持ち、セッション = B・1×1 セクタの状態にする。 */
        private static (Harness H, TerrainEditLayer A, TerrainEditLayer B, List<(uint Session, uint Sx, uint Sz, float[] Offsets)> Sent) Stage3()
        {
            var h = new Harness();
            TerrainEditLayer a = h.Terrain.AddPaintLayer("A")!;
            TerrainEditLayer b = h.Terrain.AddPaintLayer("B")!;
            h.Contribution.ApplyStroke(h.Terrain, 1, AssetId.FromGuid(a.Id), Harness.Sector(40));
            h.Contribution.AttachTerrain(h.Terrain);
            h.Contribution.BeginSession(9, AssetId.FromGuid(b.Id));
            h.Contribution.SetSessionSectors(1, 1);
            List<(uint Session, uint Sx, uint Sz, float[] Offsets)> sent = RecordAdjusts(h.Viewport);
            return (h, a, b, sent);
        }

        [Fact]
        public void ToggleVisible_SendsMinusThenPlusContribution_AndUndoes()
        {
            var (h, a, _, sent) = Stage3();

            h.Contribution.ApplyLayerOp(AssetId.FromGuid(a.Id), TerrainLayerOp.ToggleVisible, 0);
            Assert.False(a.Visible);
            Assert.All(Assert.Single(sent).Offsets, v => Assert.Equal(-0.4f, v, 5)); // 1 × 0.01 × 40

            h.Undo.Undo();
            Assert.True(a.Visible);
            Assert.Equal(2, sent.Count);
            Assert.All(sent[1].Offsets, v => Assert.Equal(0.4f, v, 5));
        }

        [Fact]
        public void SetHeightAlpha_SendsScaledDifference()
        {
            var (h, a, _, sent) = Stage3();

            h.Contribution.ApplyLayerOp(AssetId.FromGuid(a.Id), TerrainLayerOp.SetHeightAlpha, 0.25f);

            Assert.Equal(0.25f, a.HeightAlpha);
            Assert.All(Assert.Single(sent).Offsets, v => Assert.Equal(-0.3f, v, 5)); // (0.25 − 1) × 0.01 × 40
        }

        [Fact]
        public void DirectEditInDetails_IsPickedUpByRefresh()
        {
            var (h, a, _, sent) = Stage3();

            a.Visible = false; // 詳細パネルで直接(コマンドを通らない)
            h.Contribution.RefreshTarget();
            h.Contribution.RefreshTarget(); // 2 回目は差が無いので送らない

            Assert.All(Assert.Single(sent).Offsets, v => Assert.Equal(-0.4f, v, 5));
        }

        [Fact]
        public void UndoOnHiddenSessionLayer_CancelsItsContribution()
        {
            var h = new Harness();
            TerrainEditLayer a = h.Terrain.AddPaintLayer("A")!;
            h.Contribution.ApplyStroke(h.Terrain, 1, AssetId.FromGuid(a.Id), Harness.Sector(40));
            h.Contribution.AttachTerrain(h.Terrain);
            h.Contribution.BeginSession(4, AssetId.FromGuid(a.Id));
            h.Contribution.SetSessionSectors(1, 1);
            List<(uint Session, uint Sx, uint Sz, float[] Offsets)> sent = RecordAdjusts(h.Viewport);
            h.Contribution.ApplyLayerOp(AssetId.FromGuid(a.Id), TerrainLayerOp.ToggleVisible, 0); // 非表示: −0.4
            Assert.Single(sent);

            h.Undo.Undo(); // 可視に戻す: +0.4
            h.Undo.Undo(); // ストロークの Undo(表示中のセッション層 = 差分の上書きのみ・補正なし)
            Assert.Equal(2, sent.Count);

            h.Undo.Redo();  // ストロークを戻す
            h.Undo.Redo();  // 再び非表示: −0.4
            Assert.Equal(3, sent.Count);
            // 非表示のまま、セッション層のストロークを Undo: 差分の上書き + その寄与を base から引く(表示は変わらない)
            h.Contribution.ApplyStroke(h.Terrain, 2, AssetId.FromGuid(a.Id), Harness.Sector(50));
            h.Undo.Undo();
            Assert.Equal(4, sent.Count);
            Assert.All(sent[3].Offsets, v => Assert.Equal(0.1f, v, 5)); // −(0.01 × (40 − 50))
        }

        [Fact]
        public void MoveLayer_SwapsLayerAndBulks_WithoutBaseAdjust()
        {
            var (h, a, b, sent) = Stage3();
            AssetBulkData deltaA = h.Terrain.EditLayerHeightDeltas[0];

            h.Contribution.ApplyLayerOp(AssetId.FromGuid(a.Id), TerrainLayerOp.MoveUp, 0); // 上 = 後に適用 = 添字 +1
            Assert.Same(b, h.Terrain.EditLayers[0]);
            Assert.Same(a, h.Terrain.EditLayers[1]);
            Assert.Same(deltaA, h.Terrain.EditLayerHeightDeltas[1]);
            Assert.Empty(sent); // 高さは加算 = 順序で表示は変わらない

            h.Undo.Undo();
            Assert.Same(a, h.Terrain.EditLayers[0]);
            Assert.Same(deltaA, h.Terrain.EditLayerHeightDeltas[0]);
            h.Contribution.ApplyLayerOp(AssetId.FromGuid(a.Id), TerrainLayerOp.MoveDown, 0); // 最下層より下は無い
            Assert.Same(a, h.Terrain.EditLayers[0]);
        }

        /// <summary>行のドラッグ: 任意の位置へ 1 回で動かす(間の層は 1 つずつずれる・3 つの bulk も同じ添字で・Undo 1 段)。</summary>
        [Fact]
        public void MoveLayerTo_MovesLayerAndBulksAcrossSeveralPositions_AndUndoes()
        {
            var (h, a, b, sent) = Stage3();
            TerrainEditLayer c = h.Terrain.AddPaintLayer("C")!;
            var extra = new TerrainEditLayer { Name = "D", Kind = TerrainEditLayerKind.Paint }; // 詳細パネルで足した層 = bulk の枠が無い
            h.Terrain.EditLayers.Add(extra);
            AssetBulkData deltaA = h.Terrain.EditLayerHeightDeltas[0];

            h.Contribution.MoveLayerTo(AssetId.FromGuid(a.Id), 3); // A を最上位へ(0 → 3)
            Assert.Equal(new[] { b, c, extra, a }, h.Terrain.EditLayers);
            Assert.Equal(4, h.Terrain.EditLayerHeightDeltas.Count); // 枠を埋めてから動かす
            Assert.Same(deltaA, h.Terrain.EditLayerHeightDeltas[3]);
            Assert.Empty(sent); // 高さは加算 = 順序で表示は変わらない

            h.Undo.Undo();
            Assert.Equal(new[] { a, b, c, extra }, h.Terrain.EditLayers);
            Assert.Same(deltaA, h.Terrain.EditLayerHeightDeltas[0]);
            h.Undo.Redo();
            Assert.Same(a, h.Terrain.EditLayers[3]);

            h.Contribution.MoveLayerTo(AssetId.FromGuid(a.Id), 3); // 同じ位置 = 何もしない(Undo を積まない)
            h.Undo.Undo();
            Assert.Same(a, h.Terrain.EditLayers[0]);
        }

        [Fact]
        public void RenameLayer_IsUndoable_AndIgnoresEmptyOrSame()
        {
            var h = new Harness(new TerrainToolState());
            TerrainEditLayer a = h.Terrain.AddPaintLayer("A")!;
            h.Contribution.AttachTerrain(h.Terrain);

            h.Contribution.RenameLayer(AssetId.FromGuid(a.Id), "  Cliffs  ");
            Assert.Equal("Cliffs", a.Name);
            Assert.Equal("Cliffs", h.State!.Layers.Single(l => l.Id == AssetId.FromGuid(a.Id)).Name); // パネルへ出し直す
            h.Contribution.RenameLayer(AssetId.FromGuid(a.Id), "   "); // 空は受けない
            h.Contribution.RenameLayer(AssetId.FromGuid(a.Id), "Cliffs"); // 同じ名前 = Undo を積まない
            Assert.Equal("Cliffs", a.Name);

            h.Undo.Undo();
            Assert.Equal("A", a.Name);
        }

        [Fact]
        public void GeneratedLayerToggle_DoesNotSendBaseAdjust()
        {
            var (h, _, _, sent) = Stage3();
            TerrainEditLayer patches = h.Terrain.AddGeneratedLayer(TerrainEditLayerKind.Patches, "Patches")!;
            h.Contribution.RefreshTarget();

            h.Contribution.ApplyLayerOp(AssetId.FromGuid(patches.Id), TerrainLayerOp.ToggleVisible, 0);

            Assert.False(patches.Visible);
            Assert.Empty(sent); // 生成層は差分を持たない(cook が生成)= 保存 → 再 cook で反映
        }

        [Fact]
        public void BrushRadiusCommands_ScaleWithinRange()
        {
            var commands = new CommandRegistry();
            var viewport = new ViewportService();
            var contribution = new TerrainEditContribution(new RuntimeChannel(), viewport, new NullAssets(), new UndoRedoHistory(), new LogService(), commands);
            contribution.Contribute();

            Assert.True(commands.TryInvoke("Terrain.BrushRadiusUp", new CommandContext()));
            Assert.Equal(10.0f, viewport.TerrainBrush.Radius, 4); // 8 × 1.25
            for (int i = 0; i < 40; i++)
            {
                commands.TryInvoke("Terrain.BrushRadiusDown", new CommandContext());
            }
            Assert.Equal(0.25f, viewport.TerrainBrush.Radius, 4);
        }

        // ---- レイヤーの削除 / 追加の Undo ----

        [Fact]
        public void DeleteLayer_RemovesContributionAndUndoRestoresAtSameIndex()
        {
            var (h, a, b, sent) = Stage3();
            h.Contribution.SelectLayer(AssetId.FromGuid(a.Id));
            AssetBulkData deltaA = h.Terrain.EditLayerHeightDeltas[0];
            sent.Clear();

            h.Contribution.ApplyLayerOp(AssetId.FromGuid(a.Id), TerrainLayerOp.Delete, 0);

            Assert.DoesNotContain(a, h.Terrain.EditLayers);
            Assert.Same(b, h.Terrain.EditLayers[0]);
            Assert.All(Assert.Single(sent).Offsets, v => Assert.Equal(-0.4f, v, 5)); // A の寄与を引く
            Assert.Equal(AssetId.FromGuid(b.Id), h.Viewport.TerrainBrush.LayerId); // 書き込み先は既定へ

            h.Undo.Undo();
            Assert.Same(a, h.Terrain.EditLayers[0]);
            Assert.Same(deltaA, h.Terrain.EditLayerHeightDeltas[0]);
            Assert.All(sent[1].Offsets, v => Assert.Equal(0.4f, v, 5)); // 足し直す
            h.Undo.Redo();
            Assert.DoesNotContain(a, h.Terrain.EditLayers);
        }

        [Fact]
        public void DeleteHiddenLayer_SendsNoAdjust()
        {
            var (h, a, _, sent) = Stage3();
            h.Contribution.ApplyLayerOp(AssetId.FromGuid(a.Id), TerrainLayerOp.ToggleVisible, 0);
            sent.Clear();

            h.Contribution.ApplyLayerOp(AssetId.FromGuid(a.Id), TerrainLayerOp.Delete, 0);

            Assert.DoesNotContain(a, h.Terrain.EditLayers);
            Assert.Empty(sent); // 非表示 = 表示に入っていない
        }

        [Fact]
        public void TakeAndInsertEditLayer_RoundTripsBulksAndPadsShortLists()
        {
            TerrainAsset terrain = NewTerrain();
            TerrainEditLayer a = terrain.AddPaintLayer("A")!;
            TerrainEditLayer b = terrain.AddPaintLayer("B")!;
            terrain.EditLayerHeightDeltas[1] = new AssetBulkData(new byte[] { 1, 2 });
            terrain.EditLayerMaterialWeights.RemoveAt(1); // 遅延確保で短い配列

            TerrainAsset.RemovedEditLayer removed = terrain.TakeEditLayer(1)!;
            Assert.Single(terrain.EditLayers);
            terrain.InsertEditLayer(removed);

            Assert.Same(b, terrain.EditLayers[1]);
            Assert.Same(removed.HeightDelta, terrain.EditLayerHeightDeltas[1]);
            Assert.Equal(2, terrain.EditLayerMaterialWeights.Count);
            Assert.Same(a, terrain.EditLayers[0]);
        }

        [Fact]
        public void AddPaintLayer_IsUndoable()
        {
            var commands = new CommandRegistry();
            var viewport = new ViewportService();
            var undo = new UndoRedoHistory();
            var contribution = new TerrainEditContribution(new RuntimeChannel(), viewport, new NullAssets(), undo, new LogService(), commands);
            contribution.Contribute();
            TerrainAsset terrain = NewTerrain();
            TerrainEditLayer first = terrain.AddPaintLayer("Sculpt")!;
            contribution.AttachTerrain(terrain);

            Assert.True(commands.TryInvoke("Terrain.AddPaintLayer", new CommandContext()));
            Assert.Equal(2, terrain.EditLayers.Count);
            TerrainEditLayer added = terrain.EditLayers[1];
            Assert.Equal("Sculpt 2", added.Name);
            Assert.Equal(AssetId.FromGuid(added.Id), viewport.TerrainBrush.LayerId);

            undo.Undo();
            Assert.Single(terrain.EditLayers);
            Assert.Equal(AssetId.FromGuid(first.Id), viewport.TerrainBrush.LayerId);
            undo.Redo();
            Assert.Same(added, terrain.EditLayers[1]);
        }

        [Fact]
        public void BakeErosion_UsesErosionLayerScale_AndRefusesHiddenLayer()
        {
            var h = new Harness();
            var sent = new List<ZenEditor.Ipc.TerrainErosionBakeOptions>();
            h.Viewport.TerrainErosionBakeSent = o => sent.Add(o);
            h.Contribution.AttachTerrain(h.Terrain);

            h.Contribution.BakeErosion(new ZenEditor.Ipc.TerrainErosionBakeOptions()); // Erosion レイヤーがまだ無い = 既定 1 × 0.01
            Assert.Equal(0.01f, Assert.Single(sent).HeightUnit, 6);

            TerrainEditLayer erosion = h.Terrain.AddProceduralLayer("Erosion")!;
            erosion.HeightAlpha = 0.5f;
            erosion.HeightUnit = 0.02f;
            h.Contribution.BakeErosion(new ZenEditor.Ipc.TerrainErosionBakeOptions());
            Assert.Equal(0.01f, sent[1].HeightUnit, 6); // 差分の単位 = 不透明度 × 単位(表示 = 保存 → 再 cook と同じ値)

            erosion.Visible = false;
            h.Contribution.BakeErosion(new ZenEditor.Ipc.TerrainErosionBakeOptions());
            Assert.Equal(2, sent.Count); // 非表示には焼かない
        }

        // ---- ライブ cook(生成物・マテリアル ID・並べ替えを保存せずに反映)----

        [Fact]
        public void CookOnlySignature_TracksWhatTheAdditivePathCannotShow()
        {
            TerrainAsset terrain = NewTerrain();
            TerrainEditLayer paint = terrain.AddPaintLayer("Paint")!;
            TerrainEditLayer patches = terrain.AddGeneratedLayer(TerrainEditLayerKind.Patches, "Roads")!;
            string baseline = TerrainLiveCook.ComputeCookOnlySignature(terrain);

            // 速い経路が扱うもの(Paint の高さ・表示・不透明度・ロック・名前)は指紋に入らない。
            paint.Visible = false;
            paint.HeightAlpha = 0.3f;
            paint.Locked = true;
            paint.Name = "Renamed";
            terrain.EditLayerHeightDeltas[0] = new AssetBulkData(new byte[] { 1, 2, 3 });
            Assert.Equal(baseline, TerrainLiveCook.ComputeCookOnlySignature(terrain));

            patches.Visible = false; // 生成物の表示
            string afterPatchVisible = TerrainLiveCook.ComputeCookOnlySignature(terrain);
            Assert.NotEqual(baseline, afterPatchVisible);

            terrain.Patches.Add(new TerrainPatch()); // 材質なしの生成物(高さ/属性)= セクタ差分が写す → 指紋は変わらない(§13.15)
            Assert.Equal(afterPatchVisible, TerrainLiveCook.ComputeCookOnlySignature(terrain));
            terrain.Patches.Add(new TerrainPatch { MaterialId = 3 }); // マテリアル ID を持つ生成物 = ID ラスタ(cook 専用)
            string afterPatchAdd = TerrainLiveCook.ComputeCookOnlySignature(terrain);
            Assert.NotEqual(afterPatchVisible, afterPatchAdd);

            (terrain.EditLayers[0], terrain.EditLayers[1]) = (terrain.EditLayers[1], terrain.EditLayers[0]); // 順序
            Assert.NotEqual(afterPatchAdd, TerrainLiveCook.ComputeCookOnlySignature(terrain));

            string beforeMaterial = TerrainLiveCook.ComputeCookOnlySignature(terrain);
            terrain.EditLayerMaterialIds[0] = new AssetBulkData(new byte[] { 7 }); // マテリアル ID
            Assert.NotEqual(beforeMaterial, TerrainLiveCook.ComputeCookOnlySignature(terrain));

            string beforeHeightScale = TerrainLiveCook.ComputeCookOnlySignature(terrain);
            terrain.HeightScale += 10.0f; // 地形そのものの設定
            Assert.NotEqual(beforeHeightScale, TerrainLiveCook.ComputeCookOnlySignature(terrain));
        }

        [Fact]
        public void LiveCook_IsRequestedForGeneratedLayerOpsAndStrokesBelowThem()
        {
            var (h, a, b, _) = Stage3();
            var reasons = new List<string>();
            h.Contribution.LiveCookRequested += r => reasons.Add(r);

            h.Contribution.ApplyLayerOp(AssetId.FromGuid(a.Id), TerrainLayerOp.ToggleVisible, 0); // Paint のみ = 足し算で出せる
            Assert.Empty(reasons);

            h.Contribution.ApplyLayerOp(AssetId.FromGuid(a.Id), TerrainLayerOp.MoveUp, 0); // 並べ替え
            Assert.NotEmpty(reasons);
            reasons.Clear();

            TerrainEditLayer roads = h.Terrain.AddGeneratedLayer(TerrainEditLayerKind.Patches, "Roads")!; // 最上位の生成物
            h.Contribution.RefreshTarget();
            reasons.Clear();
            h.Contribution.ApplyLayerOp(AssetId.FromGuid(roads.Id), TerrainLayerOp.ToggleVisible, 0); // 生成物の表示
            Assert.NotEmpty(reasons);
            reasons.Clear();

            roads.Visible = true;
            h.Contribution.RefreshTarget();
            reasons.Clear();
            h.Contribution.ApplyStroke(h.Terrain, 5, AssetId.FromGuid(b.Id), Harness.Sector(12)); // 生成物の下を彫る
            Assert.Contains(reasons, r => r.Contains("生成物レイヤーの下"));
        }

        [Fact]
        public void ErosionSettings_ConvertTalusAngleAndClamp()
        {
            var settings = new TerrainErosionSettings { TalusAngleDegrees = 45.0f, DropletCount = 10, ErosionRadius = 99 };
            ZenEditor.Ipc.TerrainErosionBakeOptions o = settings.ToOptions();
            Assert.Equal(1.0f, o.ThermalTalusTan, 4);
            Assert.Equal(1000u, o.DropletCount);
            Assert.Equal(8u, o.ErosionRadius);
            Assert.Equal(0.01f, o.HeightUnit);
        }

        /** LoadAssetAsync を使わない経路の代役(ApplyStroke は地形を直接受け取る)。 */
        private sealed class NullAssets : IAssetManager
        {
            public bool IsDirty(AssetId id) => false;
            public IReadOnlyCollection<AssetId> DirtyAssets => Array.Empty<AssetId>();
            public void MarkDirty(AssetId id) { }
            public void ClearDirty(AssetId id) { }
            public event Action<AssetDirtyChanged>? DirtyChanged { add { } remove { } }
            public event Action<AssetId>? Saved { add { } remove { } }
            public Task<AssetHandle<T>> LoadAssetAsync<T>(AssetId id, CancellationToken cancellationToken = default) where T : Asset =>
                Task.FromResult<AssetHandle<T>>(default);
            public Task SaveAsync(Asset assetToSave) => Task.CompletedTask;
            public void NotifyExternalOverwrite(AssetId id, Asset? reloaded = null) { }
            public System.Threading.Tasks.Task ReplaceAsync(AssetId id, Asset asset, string? editorMetadata) => throw new System.NotSupportedException();
            public AssetHandle<T> Register<T>(AssetId id, T asset) where T : Asset => new(id);
            public bool TryGet<T>(AssetHandle<T> handle, out T asset) where T : Asset
            {
                asset = null!;
                return false;
            }
            public T Get<T>(AssetHandle<T> handle) where T : Asset => throw new KeyNotFoundException();
            public bool TryGetUntyped(AssetHandle handle, out Asset asset)
            {
                asset = null!;
                return false;
            }
        }
    }
}
