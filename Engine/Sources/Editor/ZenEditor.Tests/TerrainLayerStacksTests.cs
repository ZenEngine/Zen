using System;
using System.Collections.Generic;
using System.IO;
using Xunit;
using ZenEditor.Core.Assets;
using ZenEditor.Terrain;

namespace ZenEditor.Tests
{
    /// <summary>
    /// Field のスタック(Docs/Design/TerrainFields.md §3): 行の組み立て(上 = 後に適用・暗黙のボリューム・書き込み先 = 一番上の手描き)、
    /// 目 / 錠、cook へ渡す計画(Field → スロット・行の順・参照元)、保存の往復。cook が計画どおりに評価するかは
    /// TerrainCookToolTests.Cook_FieldStack_ReferenceHandOverwriteAndHiddenRows。
    /// </summary>
    public sealed class TerrainLayerStacksTests
    {
        private static readonly TerrainAttributeTable Table = TableOf(
            new TerrainAttribute { Name = "Rock", Slot = 0 },
            new TerrainAttribute { Name = "Flow", Kind = TerrainAttributeKind.Vector2, Slot = 2, Default = 128 });

        private static TerrainAttributeTable TableOf(params TerrainAttribute[] attributes)
        {
            var table = new TerrainAttributeTable();
            table.Attributes.AddRange(attributes);
            table.FixIds();
            return table;
        }

        private static TerrainAttribute Rock => Table.Attributes[0];
        private static TerrainAttribute Flow => Table.Attributes[1];

        private static TerrainFieldRow Reference(Guid field, string source, float inMin, float inMax) =>
            new() { FieldId = field, Kind = TerrainFieldRowKind.Reference, Source = source, InMin = inMin, InMax = inMax };

        [Fact]
        public void EnsurePaintRow_CreatesOnTop_AndBlockReasonFollowsTheTopPaintRow()
        {
            var asset = new TerrainAsset();
            Assert.Equal(TerrainBrushBlockReason.None, TerrainLayerStacks.PaintBlockReason(asset, Rock.Id)); // 行が無い = 塗り始めに作る
            asset.InsertFieldRow(-1, Reference(Rock.Id, TerrainFieldSources.Slope, 30, 45));
            int index = TerrainLayerStacks.EnsurePaintRow(asset, Rock.Id, out bool created);
            Assert.True(created);
            Assert.Equal(1, index); // 参照の上
            Assert.Equal(2, asset.FieldRowTargets.Count); // bulk の添字も揃う
            Assert.Equal(index, TerrainLayerStacks.EnsurePaintRow(asset, Rock.Id, out created));
            Assert.False(created);
            asset.FieldRows[index].Locked = true;
            Assert.Equal(TerrainBrushBlockReason.Locked, TerrainLayerStacks.PaintBlockReason(asset, Rock.Id));
            asset.FieldRows[index].Locked = false;
            asset.FieldRows[index].Visible = false;
            Assert.Equal(TerrainBrushBlockReason.Hidden, TerrainLayerStacks.PaintBlockReason(asset, Rock.Id));
            Assert.Equal(TerrainBrushBlockReason.None, TerrainLayerStacks.PaintBlockReason(asset, Flow.Id)); // 他の Field は無関係
        }

        [Fact]
        public void BuildAttributeStack_TopDown_WithImplicitVolumesAndStatus()
        {
            var asset = new TerrainAsset();
            asset.Patches.Add(new TerrainPatch { PaintSlot = 0 });
            asset.Patches.Add(new TerrainPatch { PaintSlot = 0 });
            asset.InsertFieldRow(-1, Reference(Rock.Id, TerrainFieldSources.Slope, 30, 45));
            int paint = TerrainLayerStacks.EnsurePaintRow(asset, Rock.Id, out _);
            List<TerrainStackRow> rows = TerrainLayerStacks.BuildAttributeStack(asset, Rock);
            Assert.Equal(3, rows.Count);
            Assert.Equal(TerrainLayerStacks.ImplicitVolumesKey(Rock.Id), rows[0].Key); // 暗黙のボリューム = 最上段
            Assert.Equal("2 個", rows[0].Status);
            Assert.Equal(TerrainLayerStacks.RowKey(asset.FieldRows[paint].Id), rows[1].Key);
            Assert.True(rows[1].IsTarget);
            Assert.Equal("未塗り", rows[1].Status);
            Assert.Equal(TerrainStackRowKind.Generated, rows[2].Kind);
            Assert.Equal("Slope 30〜45 度 → 0〜1", rows[2].Status);
            Assert.False(rows[2].CanToggleLock);

            asset.FieldRows[paint].Visible = false;
            Assert.Equal("非表示・塗れません", TerrainLayerStacks.BuildAttributeStack(asset, Rock)[1].Status);
            asset.FieldRows[0].Source = "Nope";
            Assert.Equal("参照元 \"Nope\" がありません", TerrainLayerStacks.BuildAttributeStack(asset, Rock)[2].Status);
        }

        [Fact]
        public void Toggle_Rows_ImplicitVolumesMaterialize_AndUndoRestores()
        {
            var asset = new TerrainAsset();
            asset.Patches.Add(new TerrainPatch { PaintSlot = 0 });
            int paint = TerrainLayerStacks.EnsurePaintRow(asset, Rock.Id, out _);
            TerrainFieldRow row = asset.FieldRows[paint];

            var lockChange = TerrainLayerStacks.Toggle(asset, TerrainLayerStacks.RowKey(row.Id), TerrainStackToggle.Lock);
            Assert.NotNull(lockChange);
            Assert.True(row.Locked);
            lockChange!.Value.Undo();
            Assert.False(row.Locked);

            // 暗黙のボリュームの目 = 最上段に明示の行(非表示)を作る。Undo で消える。
            var hide = TerrainLayerStacks.Toggle(asset, TerrainLayerStacks.ImplicitVolumesKey(Rock.Id), TerrainStackToggle.Visible);
            Assert.NotNull(hide);
            Assert.Equal(2, asset.FieldRows.Count);
            Assert.Equal(TerrainFieldRowKind.Volumes, asset.FieldRows[1].Kind);
            Assert.False(asset.FieldRows[1].Visible);
            Assert.Null(TerrainLayerStacks.Toggle(asset, TerrainLayerStacks.RowKey(asset.FieldRows[1].Id), TerrainStackToggle.Lock)); // 生成物の錠は無い
            hide!.Value.Undo();
            Assert.Single(asset.FieldRows);
            hide.Value.Redo();
            Assert.Equal(2, asset.FieldRows.Count);
        }

        /// <summary>並べ替えは同じ Field の隣の行とだけ入れ替える(他の Field の行・bulk の添字を壊さない)。削除は bulk ごと・Undo で同じ位置へ。</summary>
        [Fact]
        public void MoveAndRemoveRows_StayWithinTheField_AndUndoRestores()
        {
            var asset = new TerrainAsset();
            asset.InsertFieldRow(-1, Reference(Rock.Id, TerrainFieldSources.Slope, 30, 45));   // 0 Rock
            asset.InsertFieldRow(-1, new TerrainFieldRow { FieldId = Flow.Id, Name = "flow" }); // 1 Flow
            int paint = TerrainLayerStacks.EnsurePaintRow(asset, Rock.Id, out _);                // 2 Rock
            asset.SetFieldRowBulks(paint, new AssetBulkData(new byte[] { 9 }), new AssetBulkData(new byte[] { 8 }));
            Guid paintId = asset.FieldRows[paint].Id, referenceId = asset.FieldRows[0].Id;

            Assert.Null(TerrainLayerStacks.MoveRow(asset, paintId, +1)); // もう一番上
            var down = TerrainLayerStacks.MoveRow(asset, paintId, -1);   // 参照の下へ(Flow の行を飛び越える)
            Assert.NotNull(down);
            Assert.Equal(paintId, asset.FieldRows[0].Id);
            Assert.Equal("flow", asset.FieldRows[1].Name);
            Assert.Equal(referenceId, asset.FieldRows[2].Id);
            Assert.Equal(new byte[] { 8 }, asset.FieldRowBulks(0).Strength!.Load()); // bulk も一緒に動く
            down!.Value.Undo();
            Assert.Equal(paintId, asset.FieldRows[2].Id);

            var remove = TerrainLayerStacks.RemoveRow(asset, paintId);
            Assert.NotNull(remove);
            Assert.Equal(2, asset.FieldRows.Count);
            Assert.Equal(2, asset.FieldRowStrengths.Count);
            remove!.Value.Undo();
            Assert.Equal(paintId, asset.FieldRows[2].Id);
            Assert.Equal(new byte[] { 9 }, asset.FieldRowBulks(2).Target!.Load());
        }

        [Fact]
        public void BuildMaterialStack_LayersTopDown_ThenImportedBase_AndTogglesShareTheLayer()
        {
            var asset = new TerrainAsset();
            TerrainEditLayer bottom = asset.AddPaintLayer("Bottom")!;
            TerrainEditLayer top = asset.AddPaintLayer("Top")!;
            asset.EditLayerMaterialIds[1] = new AssetBulkData(new byte[] { 7 });
            List<TerrainStackRow> rows = TerrainLayerStacks.BuildMaterialStack(asset);
            Assert.Equal(new[] { TerrainLayerStacks.MaterialKey(top.Id), TerrainLayerStacks.MaterialKey(bottom.Id), TerrainLayerStacks.MaterialBaseKey },
                rows.ConvertAll(r => r.Key));
            Assert.True(rows[0].Contributes);
            Assert.Equal("マテリアルなし", rows[1].Status);
            var hide = TerrainLayerStacks.Toggle(asset, rows[0].Key, TerrainStackToggle.Visible);
            Assert.NotNull(hide);
            Assert.False(top.MaterialVisible);
            Assert.True(top.Visible);
            hide!.Value.Undo();
            Assert.True(top.MaterialVisible);
            Assert.NotNull(TerrainLayerStacks.Toggle(asset, TerrainLayerStacks.MaterialBaseKey, TerrainStackToggle.Visible));
            Assert.False(asset.MaterialBaseVisible);
        }

        /// <summary>計画 = Field → スロット・型・既定値・行の順(添字)・暗黙のボリューム(v)・参照元。空の Field は層を作らない。</summary>
        [Fact]
        public void FieldPlan_ListsRowsInOrder_WithSourcesAndImplicitVolumes()
        {
            var asset = new TerrainAsset();
            asset.Patches.Add(new TerrainPatch { PaintSlot = 0 });
            asset.InsertFieldRow(-1, Reference(Rock.Id, TerrainFieldSources.Slope, 30, 45)); // 0
            TerrainLayerStacks.EnsurePaintRow(asset, Rock.Id, out _);                       // 1
            TerrainFieldPlan.Result plan = TerrainFieldPlan.Build(asset, Table);
            Assert.Empty(plan.Errors);
            string[] lines = plan.Text.TrimEnd('\n').Split('\n');
            Assert.Equal(TerrainFieldPlan.Header, lines[0]);
            Assert.Equal("field 0 0 0 0 1 v", lines[1]);      // Rock: 参照 → 手描き → 暗黙のボリューム
            Assert.Equal("source 0 Slope", lines[2]);
            Assert.Equal("field 2 2 128", lines[3]);           // Flow: 行は無いが既定値 128 = 層を作る
            Assert.Equal(4, lines.Length);

            // 参照元が無い / Vector2 に参照 / 表に無い Field の行 = エラー(行は計画に入らない)。
            asset.FieldRows[0].Source = "Nope";
            asset.InsertFieldRow(-1, Reference(Flow.Id, TerrainFieldSources.Height, 0, 100));
            asset.InsertFieldRow(-1, new TerrainFieldRow { FieldId = Guid.NewGuid(), Name = "orphan" });
            plan = TerrainFieldPlan.Build(asset, Table);
            Assert.Equal(3, plan.Errors.Count);
            Assert.DoesNotContain("source 0", plan.Text);
            Assert.Contains("field 2 2 128\n", plan.Text); // Vector2 の参照の行は入らない
        }

        [Fact]
        public void FieldRows_RoundTripThroughTheAssetFile_WithAlignedBulks()
        {
            var types = new AssetTypeRegistry();
            types.RegisterType(new AssetTypeDescriptor { Type = typeof(TerrainAsset), DisplayName = "Terrain" });
            var serializer = new AssetSerializer(types);
            var asset = new TerrainAsset { MaterialBaseVisible = false };
            asset.AddPaintLayer("L")!.MaterialVisible = false;
            asset.InsertFieldRow(-1, Reference(Rock.Id, TerrainFieldSources.Slope, 30, 45));
            int paint = TerrainLayerStacks.EnsurePaintRow(asset, Rock.Id, out _);
            asset.SetFieldRowBulks(paint, new AssetBulkData(new byte[] { 1, 2 }), new AssetBulkData(new byte[] { 3, 4 }));
            asset.FieldRows[paint].Locked = true;
            string path = Path.Combine(Path.GetTempPath(), "ZenFieldRows_" + Guid.NewGuid().ToString("N") + ".znasset");
            try
            {
                File.WriteAllBytes(path, serializer.Write(asset, AssetId.New(), editorMetadata: null));
                var loaded = Assert.IsType<TerrainAsset>(serializer.Read(path));
                Assert.False(loaded.MaterialBaseVisible);
                Assert.False(loaded.EditLayers[0].MaterialVisible);
                Assert.Equal(2, loaded.FieldRows.Count);
                Assert.Equal(TerrainFieldRowKind.Reference, loaded.FieldRows[0].Kind);
                Assert.Equal(45.0f, loaded.FieldRows[0].InMax);
                Assert.Equal(Rock.Id, loaded.FieldRows[1].FieldId);
                Assert.True(loaded.FieldRows[1].Locked);
                (AssetBulkData? target, AssetBulkData? strength) = loaded.FieldRowBulks(1);
                Assert.Equal(new byte[] { 1, 2 }, target!.Load());
                Assert.Equal(new byte[] { 3, 4 }, strength!.Load());
                Assert.Null(loaded.FieldRowBulks(0).Target); // 参照の行は bulk を持たない
            }
            finally
            {
                File.Delete(path);
            }
        }

        /// <summary>属性の ID: 名前から決定的 → 読み込み / 既定表で実体化されると改名しても変わらない。</summary>
        [Fact]
        public void AttributeId_IsStableAcrossRenameOnceFixed()
        {
            var a = new TerrainAttribute { Name = "Rock" };
            Guid derived = a.Id;
            Assert.Equal(TerrainAttribute.NameGuid("Rock"), derived);
            a.FixId();
            a.Name = "Stone";
            Assert.Equal(derived, a.Id);
            TerrainAttributeTable roundTrip = TerrainAttributes.Deserialize(TerrainAttributes.Serialize(TableOf(a)))!;
            Assert.Equal(derived, roundTrip.Attributes[0].Id);
            Assert.NotNull(roundTrip.FindById(derived));
        }
    }
}
