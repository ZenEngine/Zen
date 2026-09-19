using System;
using System.Collections.Generic;
using System.Linq;
using Xunit;
using ZenEditor.Core.Assets;
using ZenEditor.Material;
using ZenEditor.Material.Model;
using ZenEditor.Material.Model.Nodes;
using ZenEditor.MaterialInstanceEditor.ViewModels;
using ZenEditor.Mathematics;
using ZenEditor.Primitives;
using ZenEditor.Reflection;

namespace ZenEditor.Tests
{
    /// <summary>
    /// Material Instance エディタのフィールド表構築(<see cref="MaterialInstanceRows"/>)— UI 非依存の中核
    /// (詳細パネルへ渡す Property / スロット / baseline を組む)。
    ///
    /// このテストが固定する不変条件:
    ///  - 実効パラメータ集合は根グラフが定義(Masked のときだけ暗黙クリップ値スカラが生える)
    ///  - baseline(継承値)= 祖先チェーン(leaf を除く)の leaf-wins マージ
    ///  - スロットの Get = leaf の override 実体(あれば)、なければ継承値
    ///  - スロットの Set = 継承値と異なる値で override を upsert、継承値と同値で override を削除
    ///    (詳細パネルの Reset = baseline へ Set = override 解除、が成立する根拠)
    ///  - 実効集合に無い Guid の leaf override は孤立行(Remove でリストから消える)
    ///  - 親ピッカーの循環判定は自分自身/到達可能チェーン/深さ超過を弾く
    /// </summary>
    public sealed class MaterialInstanceEditorTests
    {
        private readonly Guid _roughnessId = Guid.NewGuid();
        private readonly Guid _tintId = Guid.NewGuid();
        private readonly Guid _vectorId = Guid.NewGuid();
        private readonly Guid _textureId = Guid.NewGuid();

        private MaterialAsset BuildRoot(
            MaterialBlendMode blendMode = MaterialBlendMode.Opaque, float clipValue = 0.5f)
        {
            var graph = new MaterialGraph();
            graph.Add(new ScalarParameterNode { ParameterId = _roughnessId, ParameterName = "Roughness", Value = 0.25f });
            graph.Add(new ScalarParameterNode { ParameterId = _tintId, ParameterName = "Tint", Value = 0.5f });
            graph.Add(new VectorParameterNode
            {
                ParameterId = _vectorId, ParameterName = "TintColor",
                Value = new LinearColor(0.1f, 0.2f, 0.3f, 0.4f),
            });
            graph.Add(new TextureSampleNode
            {
                ParameterId = _textureId, ParameterName = "Albedo",
                Texture = (ZenEditor.Core.Assets.HardAssetId<Texture2DAsset>)new AssetId(1UL, 2UL),
            });
            graph.Output.BlendMode = blendMode;
            graph.Output.OpacityMaskClipValue = clipValue;
            return new MaterialAsset { Graph = MaterialGraphDocument.FromGraph(graph) };
        }

        private static Property Field(MaterialInstanceRows.Result rows, string name) =>
            rows.Fields.Single(f => f.Name == name);

        private static IValueSlot Slot(MaterialInstanceRows.Result rows, string name) =>
            rows.Target.Slot(Field(rows, name));

        private static float ScalarOf(PropertyValue? value) =>
            (float)Assert.IsType<ScalarValue>(value).AsDouble();

        [Fact]
        public void Build_InheritedValues_AncestorOverridesApply_LeafWins()
        {
            MaterialAsset root = BuildRoot();

            // 中間(祖先): roughness を 0.4 に override。
            var mid = new MaterialInstanceAsset();
            mid.ScalarOverrides.Add(new MaterialScalarOverride { ParameterId = _roughnessId, Value = 0.4f });

            // leaf: roughness を 0.9 に override(baseline の表示は祖先の 0.4 のまま)。
            var leaf = new MaterialInstanceAsset();
            leaf.ScalarOverrides.Add(new MaterialScalarOverride { ParameterId = _roughnessId, Value = 0.9f });

            MaterialInstanceRows.Result rows = MaterialInstanceRows.Build(
                root, new[] { mid, leaf }, changed: () => { });

            string rough = MaterialInstanceRows.ScalarFieldName(_roughnessId);
            Assert.Equal("Roughness", Field(rows, rough).EffectiveDisplayName); // 表示名は親の現在名
            Assert.Equal(0.9f, ScalarOf(Slot(rows, rough).Get()));              // 表示は leaf の override
            Assert.Equal(0.4f, ScalarOf(rows.Baselines[rough]));                // 継承値は祖先の override(leaf-wins)

            // override の無いパラメータはノード既定が継承値(= 表示値と一致 → 変更マークなし)。
            string tint = MaterialInstanceRows.ScalarFieldName(_tintId);
            Assert.Equal(0.5f, ScalarOf(Slot(rows, tint).Get()));
            Assert.Equal(0.5f, ScalarOf(rows.Baselines[tint]));

            // ベクタ/テクスチャも実効集合に載る(根グラフ由来)。
            Assert.Single(rows.Fields, f => f.Name == MaterialInstanceRows.VectorFieldName(_vectorId));
            Assert.Single(rows.Fields, f => f.Name == MaterialInstanceRows.TextureFieldName(_textureId));
            Assert.Empty(rows.Orphans);
        }

        [Fact]
        public void Build_MaskedClipValue_RowOnlyWhenMasked()
        {
            var leaf = new MaterialInstanceAsset();
            string clip = MaterialInstanceRows.ScalarFieldName(MaterialParameterIds.OpacityMaskClipValueId);

            MaterialInstanceRows.Result opaque = MaterialInstanceRows.Build(
                BuildRoot(MaterialBlendMode.Opaque), new[] { leaf }, () => { });
            Assert.DoesNotContain(opaque.Fields, f => f.Name == clip);

            MaterialInstanceRows.Result masked = MaterialInstanceRows.Build(
                BuildRoot(MaterialBlendMode.Masked, clipValue: 0.33f), new[] { leaf }, () => { });
            Assert.Equal(0.33f, ScalarOf(masked.Baselines[clip])); // 既定 = 出力ノードのクリップ値
        }

        [Fact]
        public void ScalarSet_UpsertsOverride_And_InheritedValueRemovesEntry()
        {
            MaterialAsset root = BuildRoot();
            var mid = new MaterialInstanceAsset();
            mid.ScalarOverrides.Add(new MaterialScalarOverride { ParameterId = _roughnessId, Value = 0.4f });
            var leaf = new MaterialInstanceAsset();

            int changedCount = 0;
            MaterialInstanceRows.Result rows = MaterialInstanceRows.Build(
                root, new[] { mid, leaf }, () => changedCount++);
            Assert.Equal(0, changedCount); // 構築だけでは変更通知しない(リストにも書かない)
            Assert.Empty(leaf.ScalarOverrides);

            IValueSlot slot = Slot(rows, MaterialInstanceRows.ScalarFieldName(_roughnessId));

            // 継承値と異なる値 → override 実体が生える(名前は親の現在名からシード)。
            slot.Set(new ScalarValue(0.8));
            MaterialScalarOverride entry = Assert.Single(leaf.ScalarOverrides);
            Assert.Equal(_roughnessId, entry.ParameterId);
            Assert.Equal(0.8f, entry.Value);
            Assert.Equal("Roughness", entry.ParameterName);
            Assert.Equal(1, changedCount);

            // 再編集は実体へ書き戻る(増えない)。
            slot.Set(new ScalarValue(0.7));
            Assert.Equal(0.7f, Assert.Single(leaf.ScalarOverrides).Value);
            Assert.Equal(2, changedCount);

            // 継承値と同値へ Set(= 詳細パネルの Reset)→ 実体が消え、表示は継承値へ戻る。
            slot.Set(new ScalarValue(0.4));
            Assert.Empty(leaf.ScalarOverrides);
            Assert.Equal(0.4f, ScalarOf(slot.Get()));
            Assert.Equal(3, changedCount);

            // 同値の再 Set は no-op(変更通知しない)。
            slot.Set(new ScalarValue(0.4));
            Assert.Equal(3, changedCount);
        }

        [Fact]
        public void VectorRow_ComponentEdit_WritesThrough()
        {
            MaterialAsset root = BuildRoot();
            var leaf = new MaterialInstanceAsset();

            MaterialInstanceRows.Result rows = MaterialInstanceRows.Build(root, new[] { leaf }, () => { });
            IValueSlot slot = Slot(rows, MaterialInstanceRows.VectorFieldName(_vectorId));

            // 継承(ノード既定)の写しが読める。
            StructValue value = Assert.IsType<StructValue>(slot.Get());
            Assert.Equal(0.2f, ScalarOf(value.Field("G")));

            // 成分編集(子スロット = read-modify-write)→ override 実体が生えて他成分は継承値のまま。
            slot.Child(new Property { Name = "G", Type = ZnTypeRef.Float }).Set(new ScalarValue(0.9));

            MaterialVectorOverride entry = Assert.Single(leaf.VectorOverrides);
            Assert.Equal(new LinearColor(0.1f, 0.9f, 0.3f, 0.4f), entry.Value);
            Assert.Equal("TintColor", entry.ParameterName);

            // 継承値と同じ色へ戻す(= Reset)→ 実体が消える。
            slot.Set(MaterialInstanceRows.ColorStruct(new LinearColor(0.1f, 0.2f, 0.3f, 0.4f)));
            Assert.Empty(leaf.VectorOverrides);
        }

        [Fact]
        public void TextureSet_UpsertsOverride_And_InheritedValueRemovesEntry()
        {
            MaterialAsset root = BuildRoot();
            var leaf = new MaterialInstanceAsset();
            var replacement = AssetId.New();

            MaterialInstanceRows.Result rows = MaterialInstanceRows.Build(root, new[] { leaf }, () => { });
            IValueSlot slot = Slot(rows, MaterialInstanceRows.TextureFieldName(_textureId));

            // 値表現は AssetId 文字列(アセットピッカー編集子と同じ契約)。
            Assert.Equal(new AssetId(1UL, 2UL).ToString(),
                Assert.IsType<ScalarValue>(slot.Get()).AsString());

            slot.Set(new ScalarValue(replacement.ToString()));
            MaterialTextureOverride entry = Assert.Single(leaf.TextureOverrides);
            Assert.Equal(replacement, entry.Texture.Value);
            Assert.Equal("Albedo", entry.ParameterName);

            slot.Set(new ScalarValue(new AssetId(1UL, 2UL).ToString())); // 継承値へ = override 解除
            Assert.Empty(leaf.TextureOverrides);
        }

        [Fact]
        public void OrphanOverride_IsListed_And_RemoveDeletesEntry()
        {
            MaterialAsset root = BuildRoot();
            var leaf = new MaterialInstanceAsset();
            Guid orphanId = Guid.NewGuid(); // 根グラフに存在しない = 親側で削除/作り直し
            leaf.ScalarOverrides.Add(new MaterialScalarOverride
            {
                ParameterId = orphanId, ParameterName = "OldParam", Value = 1.0f,
            });

            int changedCount = 0;
            MaterialInstanceRows.Result rows = MaterialInstanceRows.Build(
                root, new[] { leaf }, () => changedCount++);

            OrphanOverrideRowViewModel orphan = Assert.Single(rows.Orphans);
            Assert.Equal(orphanId, orphan.ParameterId);
            Assert.Equal("scalar", orphan.Kind);
            Assert.Equal("OldParam", orphan.Name);

            orphan.RemoveCommand.Execute(null);
            Assert.Empty(leaf.ScalarOverrides);
            Assert.Equal(1, changedCount);
        }

        [Fact]
        public void OrphanClassification_IsKindScoped()
        {
            // 同じ Guid でも kind が違えば別物(cook の kind 照合と同じ)。スカラ実効集合にある Guid を
            // ベクタ override が指していたら、それは孤立として出す。
            MaterialAsset root = BuildRoot();
            var leaf = new MaterialInstanceAsset();
            leaf.VectorOverrides.Add(new MaterialVectorOverride
            {
                ParameterId = _roughnessId, ParameterName = "Roughness", Value = LinearColor.White,
            });

            MaterialInstanceRows.Result rows = MaterialInstanceRows.Build(root, new[] { leaf }, () => { });

            OrphanOverrideRowViewModel orphan = Assert.Single(rows.Orphans);
            Assert.Equal("vector", orphan.Kind);
            Assert.Equal(_roughnessId, orphan.ParameterId);
        }

        // ===== 親ピッカーの循環判定 =====

        [Fact]
        public void WouldCreateCycle_SelfCandidate_IsRejected()
        {
            var self = AssetId.New();
            Assert.True(MaterialInstanceRows.WouldCreateCycle(self, self, _ => AssetId.Empty));
        }

        [Fact]
        public void WouldCreateCycle_ChainReachingSelf_IsRejected()
        {
            // self ← a ← b(候補)。b を親にすると b→a→self で循環。
            var self = AssetId.New();
            var a = AssetId.New();
            var b = AssetId.New();
            var parents = new Dictionary<AssetId, AssetId> { [b] = a, [a] = self };

            Assert.True(MaterialInstanceRows.WouldCreateCycle(
                b, self, id => parents.GetValueOrDefault(id, AssetId.Empty)));
        }

        [Fact]
        public void WouldCreateCycle_IndependentChain_IsAllowed()
        {
            var self = AssetId.New();
            var candidate = AssetId.New();
            var root = AssetId.New();
            var parents = new Dictionary<AssetId, AssetId> { [candidate] = root };

            Assert.False(MaterialInstanceRows.WouldCreateCycle(
                candidate, self, id => parents.GetValueOrDefault(id, AssetId.Empty)));
        }

        [Fact]
        public void WouldCreateCycle_DepthCapExceeded_IsRejectedConservatively()
        {
            // 自己ループ(self を含まない)= 遡上が終わらない。上限で打ち切り循環扱いにする。
            var self = AssetId.New();
            var a = AssetId.New();
            Assert.True(MaterialInstanceRows.WouldCreateCycle(a, self, _ => a, depthCap: 8));
        }
    }
}
