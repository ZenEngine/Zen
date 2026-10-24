using System;
using System.Collections.Generic;
using System.Linq;
using Xunit;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Serialization;
using ZenEditor.Prefab;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Entities;
using ZenEditor.UndoRedo;

namespace ZenEditor.Tests
{
    /// <summary>
    /// Prefab の上書きの不具合の修正(2026-10-08。Docs/Design/ContainerSerializationKnownIssues.md)を、
    /// 不具合の筋書きそのままで固定する。
    /// </summary>
    public sealed class PrefabOverrideContainerFixTests
    {
        private sealed class Source : IPrefabSource
        {
            private readonly Dictionary<AssetId, PrefabAsset> _prefabs = new();

            public void Set(AssetId id, PrefabAsset prefab) => _prefabs[id] = prefab;

            public PrefabAsset? Load(AssetId id) => _prefabs.TryGetValue(id, out PrefabAsset? p) ? p : null;
        }

        private static TypeRegistry BuildSchema()
        {
            var component = new ZnClass { Id = "EntityComponent", Name = "EntityComponent", Fields = Array.Empty<Property>() };
            var data = new ZnClass
            {
                Id = "DataComponent",
                Name = "DataComponent",
                BaseId = "EntityComponent",
                Fields = new[]
                {
                    new Property { Name = "_x", Type = ZnTypeRef.Float },
                    new Property { Name = "_y", Type = ZnTypeRef.Float },
                    new Property { Name = "_items", Type = ZnTypeRef.Array(ZnTypeRef.Float) },
                    new Property { Name = "_slots", Type = ZnTypeRef.Array(ZnTypeRef.Float), Flags = PropertyFlags.FixedSlots },
                    new Property { Name = "_big", Type = ZnTypeRef.Int },
                    new Property { Name = "_velocity", Type = ZnTypeRef.Float, Aliases = new[] { "_speed" } },
                },
            };
            return new TypeRegistry("test", new ZnType[] { component, data });
        }

        private static ArrayValue Floats(params float[] values)
        {
            var array = new ArrayValue();
            array.Items.AddRange(values.Select(v => (PropertyValue)new ScalarValue(v)));
            return array;
        }

        private static float[] ReadFloats(ComponentInstance component, string field) =>
            ((ArrayValue?)component.Values.Field(field))?.Items.Select(v => (float)((ScalarValue)v).AsDouble()).ToArray()
            ?? Array.Empty<float>();

        private static double ReadFloat(ComponentInstance component, string field) =>
            ((ScalarValue)component.Values.Field(field)!).AsDouble();

        private static PrefabAsset MakeTemplate(EntityFactory factory, Action<StructValue> fill)
        {
            var prefab = new PrefabAsset { Name = "T" };
            prefab.BindSchema(factory.Registry);
            var root = new Entity("Root") { Id = new EntityId(1) };
            ComponentInstance component = factory.CreateComponent("DataComponent")!;
            component.Id = new ComponentId(1);
            root.AddComponent(component);
            fill(component.Values);
            prefab.Entities.Add(root);
            return prefab;
        }

        private sealed class Fixture
        {
            public TypeRegistry Schema { get; } = BuildSchema();
            public EntityFactory Factory { get; }
            public Source Source { get; } = new();
            public AssetId Id { get; } = new(1, 0);
            public LevelAsset Level { get; } = new() { Name = "L" };
            public UndoRedoHistory Undo { get; private set; } = new();
            public PrefabLevelExtension Extension { get; private set; }
            public EntityDocument Doc { get; private set; }

            public Fixture(Action<StructValue> template)
            {
                Factory = new EntityFactory(Schema);
                Source.Set(Id, MakeTemplate(Factory, template));
                Level.BindSchema(Schema);
                Extension = new PrefabLevelExtension(Source, Factory);
                Doc = new EntityDocument(Level, Undo, new[] { Extension });
                Extension.Instantiate(Doc, Id, EntityId.None, 0);
            }

            public Entity Root => Level.Entities.Single(e => e.DerivedFrom is PrefabLink);

            public ComponentInstance Component => Root.Components.Single();

            public PrefabLink ComponentLink => (PrefabLink)Component.DerivedFrom!;

            public bool Overridden(string path) => Extension.IsOverridden(Doc, ComponentLink, path);

            /// <summary>文書の編集入口で値を変える(詳細パネル・ギズモと同じ 1 操作 = 1 Undo)。</summary>
            public void Edit(Action<StructValue> mutate)
            {
                var values = (StructValue)Component.Values.Clone();
                mutate(values);
                Doc.ApplyLocalChange(new SetComponentValuesChange(Root.Id, Component, values));
            }

            public void ChangeTemplate(Action<StructValue> fill)
            {
                Source.Set(Id, MakeTemplate(Factory, fill));
                Extension.Propagate(Doc, Id);
            }

            public IReadOnlyList<PropertyOverrideRecord> Saved()
            {
                Doc.Session.PrepareForSave();
                return PrefabLevelExtension.Read(Level).Instances.Single().Properties;
            }

            /// <summary>保存データの上書きの記録を書き換えて開き直す(古い形式・壊れた記録の再現)。</summary>
            public void ReopenWith(Action<PrefabInstanceRecord> editRecord)
            {
                Doc.Session.PrepareForSave();
                PrefabExtensionData data = PrefabLevelExtension.Read(Level);
                editRecord(data.Instances.Single());
                DocumentExtensionRecord blob = Level.Extensions.Single(e => e.Kind == PrefabLevelExtension.ExtensionKind);
                blob.Data = new FieldTaggedSerializer().SerializeRuntime(data);
                Extension = new PrefabLevelExtension(Source, Factory);
                Undo = new UndoRedoHistory();
                Doc = new EntityDocument(Level, Undo, new[] { Extension });
            }
        }

        [Fact]
        public void SameLengthArrayEdit_IsAWholeArrayOverride_AndTemplateInsertDoesNotHitAnotherElement()
        {
            // 旧: 長さが同じ配列は位置 [1] で上書き → テンプレートが先頭に挿入すると、上書きが元の A(今は [1])へ当たっていた。
            var f = new Fixture(v => v.Fields["_items"] = Floats(1, 2));
            f.Edit(v => v.Fields["_items"] = Floats(1, 20));
            Assert.Equal("_items", Assert.Single(f.Saved()).Field);

            f.ChangeTemplate(v => v.Fields["_items"] = Floats(0, 1, 2));

            Assert.Equal(new[] { 1f, 20f }, ReadFloats(f.Component, "_items")); // 配列全体の上書きを保つ(別要素へ当たらない)
            Assert.True(f.Overridden("_items[0]")); // 要素の行も上書き扱い(配列全体の内側)
        }

        [Fact]
        public void FixedSlots_AreOverriddenPerSlot_AndUntouchedSlotsFollowTheTemplate()
        {
            // マテリアルのスロットのように数と順序を持ち主が決める配列は、スロット番号ごとに上書きする(疎に保存される)。
            var f = new Fixture(v => v.Fields["_slots"] = new ArrayValue());
            f.Edit(v => v.Fields["_slots"] = Floats(0, 0, 7));
            Assert.Equal("_slots[2]", Assert.Single(f.Saved()).Field);

            f.ChangeTemplate(v => v.Fields["_slots"] = Floats(5));

            Assert.Equal(new[] { 5f, 0f, 7f }, ReadFloats(f.Component, "_slots"));
        }

        [Fact]
        public void LegacyElementRecord_OnNonSlotArray_IsMigratedToTheWholeArray()
        {
            // 旧形式の `_items[1]` は、読み込んだ見た目のまま配列全体の上書きへ移る(以後、位置で別の要素へ当たらない)。
            var f = new Fixture(v => v.Fields["_items"] = Floats(1, 2));
            f.Edit(v => v.Fields["_items"] = Floats(1, 20));
            f.ReopenWith(record =>
            {
                record.Properties.Clear();
                record.Properties.Add(new PropertyOverrideRecord
                {
                    Path = string.Empty, ComponentLocalId = 1, Field = "_items[1]", ValueJson = "20",
                });
            });

            PropertyOverrideRecord saved = Assert.Single(f.Saved());
            Assert.Equal("_items", saved.Field);
            Assert.Equal(new[] { 1f, 20f }, ReadFloats(f.Component, "_items"));
        }

        [Fact]
        public void LegacyElementRecord_ThatDidNotApply_KeepsItsValue()
        {
            // 旧形式の `_items[2]` がテンプレートの短い配列に当たらなかった(読み込んだ見た目に無い)なら、配列全体へ移さない
            // (移すと上書きの値 20 が消える)。宛先が解決できない記録として値ごと持ち越す。
            var f = new Fixture(v => v.Fields["_items"] = Floats(1, 2));
            f.Edit(v => v.Fields["_x"] = new ScalarValue(5f));
            f.ReopenWith(record => record.Properties.Add(new PropertyOverrideRecord
            {
                Path = string.Empty, ComponentLocalId = 1, Field = "_items[2]", ValueJson = "20",
            }));

            IReadOnlyList<PropertyOverrideRecord> saved = f.Saved();
            Assert.Contains(saved, r => r.Field == "_items[2]" && r.ValueJson == "20");
            Assert.DoesNotContain(saved, r => r.Field == "_items");
        }

        [Fact]
        public void LegacyElementRecords_MixedAppliedAndUnapplied_KeepTheUnappliedValue()
        {
            // `_items[0]`=10(当たる)と `_items[2]`=20(テンプレートが短く当たらない)。前者は配列全体へ移り、後者は吸収されずに残る。
            var f = new Fixture(v => v.Fields["_items"] = Floats(1, 2));
            f.Edit(v => v.Fields["_x"] = new ScalarValue(5f));
            f.ReopenWith(record =>
            {
                record.Properties.Add(new PropertyOverrideRecord
                {
                    Path = string.Empty, ComponentLocalId = 1, Field = "_items[0]", ValueJson = "10",
                });
                record.Properties.Add(new PropertyOverrideRecord
                {
                    Path = string.Empty, ComponentLocalId = 1, Field = "_items[2]", ValueJson = "20",
                });
            });

            IReadOnlyList<PropertyOverrideRecord> saved = f.Saved();
            Assert.Contains(saved, r => r.Field == "_items");
            Assert.Contains(saved, r => r.Field == "_items[2]" && r.ValueJson == "20");
            Assert.Equal(new[] { 10f, 2f }, ReadFloats(f.Component, "_items"));
        }

        [Fact]
        public void UnresolvableOverride_IsKeptOnSave()
        {
            // 宛先が解決できない記録(型が変わった・範囲外のスロット等)を、保存で黙って落とさない。
            var f = new Fixture(v => v.Fields["_x"] = new ScalarValue(1f));
            f.Edit(v => v.Fields["_x"] = new ScalarValue(5f));
            f.ReopenWith(record => record.Properties.Add(new PropertyOverrideRecord
            {
                Path = string.Empty, ComponentLocalId = 1, Field = "_slots[100000]", ValueJson = "3",
            }));

            IReadOnlyList<PropertyOverrideRecord> saved = f.Saved();
            Assert.Contains(saved, r => r.Field == "_slots[100000]" && r.ValueJson == "3");
            Assert.Contains(saved, r => r.Field == "_x");
        }

        [Fact]
        public void UndoAfterPropagation_DoesNotRollBackUneditedFields_OrPinThemAsOverrides()
        {
            // テンプレート x=1,y=1 → インスタンスが x=5 → テンプレートの y を 9 へ → インスタンスの編集を Undo。
            // 期待: x=1(テンプレート), y=9(伝播ぶん)。旧: y=1 へ戻り、y まで上書きとして焼き付いていた。
            var f = new Fixture(v => { v.Fields["_x"] = new ScalarValue(1f); v.Fields["_y"] = new ScalarValue(1f); });
            f.Edit(v => v.Fields["_x"] = new ScalarValue(5f));
            f.ChangeTemplate(v => { v.Fields["_x"] = new ScalarValue(1f); v.Fields["_y"] = new ScalarValue(9f); });
            Assert.Equal(9.0, ReadFloat(f.Component, "_y"), 3);

            f.Undo.Undo();

            Assert.Equal(1.0, ReadFloat(f.Component, "_x"), 3);
            Assert.Equal(9.0, ReadFloat(f.Component, "_y"), 3);
            Assert.False(f.Overridden("_y"));
            Assert.False(f.Overridden("_x"));
            Assert.Empty(f.Saved());

            f.Undo.Redo(); // Redo も同じ: x の上書きだけが戻り、y はテンプレートの今の値
            Assert.Equal(5.0, ReadFloat(f.Component, "_x"), 3);
            Assert.Equal(9.0, ReadFloat(f.Component, "_y"), 3);
            Assert.False(f.Overridden("_y"));
        }

        [Fact]
        public void AliasedRecord_IsResavedUnderTheCurrentName()
        {
            // 旧名 `_speed` の記録(alias で読める)は、値がテンプレートと同じでも、再保存で現行名 `_velocity` へ移る。
            var f = new Fixture(v => v.Fields["_velocity"] = new ScalarValue(2f));
            f.Edit(v => v.Fields["_x"] = new ScalarValue(5f));
            f.ReopenWith(record => record.Properties.Add(new PropertyOverrideRecord
            {
                Path = string.Empty, ComponentLocalId = 1, Field = "_speed", ValueJson = "2",
            }));

            IReadOnlyList<PropertyOverrideRecord> saved = f.Saved();
            Assert.Contains(saved, r => r.Field == "_velocity");
            Assert.DoesNotContain(saved, r => r.Field == "_speed");
        }

        [Fact]
        public void AliasedRecord_UndoAfterEdit_ReturnsToTheOverrideValue()
        {
            // 旧名 `_speed`=2 を読み込み → 3 へ編集 → Undo で 2(上書きの値)へ戻る。旧: 保存時にだけ名前を揃えていたので、
            // Undo の記録(旧名)と食い違い、テンプレートの 1 へ戻っていた。
            var f = new Fixture(v => v.Fields["_velocity"] = new ScalarValue(1f));
            f.Edit(v => v.Fields["_x"] = new ScalarValue(5f));
            f.ReopenWith(record => record.Properties.Add(new PropertyOverrideRecord
            {
                Path = string.Empty, ComponentLocalId = 1, Field = "_speed", ValueJson = "2",
            }));
            Assert.Equal(2.0, ReadFloat(f.Component, "_velocity"), 3);

            f.Edit(v => v.Fields["_velocity"] = new ScalarValue(3f));
            f.Saved();
            f.Undo.Undo();

            Assert.Equal(2.0, ReadFloat(f.Component, "_velocity"), 3);
            Assert.True(f.Overridden("_velocity"));
            Assert.Contains(f.Saved(), r => r.Field == "_velocity" && r.ValueJson == "2");
        }

        [Fact]
        public void Int64Override_SurvivesSaveAndReapply()
        {
            // 旧: JSON の取り込みが double を経由し、2^53 を超える整数が丸まった(9007199254740993 → 9007199254740992)。
            var f = new Fixture(v => v.Fields["_big"] = new ScalarValue(0L));
            f.Edit(v => v.Fields["_big"] = new ScalarValue(9007199254740993L));
            f.ReopenWith(_ => { });
            Entity root = f.Level.Entities.Single(e => e.DerivedFrom is PrefabLink);
            Assert.Equal(9007199254740993L, ((ScalarValue)root.Components.Single().Values.Field("_big")!).AsInt());
        }

        [Fact]
        public void RevertWithoutValueChange_IsUndoableAndDirty()
        {
            // 値がテンプレートと同じ上書きの Revert は、値を書かないので以前は履歴にも dirty にも載らなかった。
            var f = new Fixture(v => v.Fields["_x"] = new ScalarValue(1f));
            f.Edit(v => v.Fields["_x"] = new ScalarValue(5f));
            f.Edit(v => v.Fields["_x"] = new ScalarValue(1f));
            f.Doc.Session.PrepareForSave();
            f.Doc.ClearDirty();
            int applied = f.Undo.AppliedCount;

            f.Extension.Revert(f.Doc, f.ComponentLink, "_x", () => { });

            Assert.False(f.Overridden("_x"));
            Assert.Equal(applied + 1, f.Undo.AppliedCount);
            Assert.True(f.Doc.Session.IsDirty);
            f.Undo.Undo();
            Assert.True(f.Overridden("_x")); // Undo で記録が戻る
        }

        [Fact]
        public void RevertWithoutValueChange_UndoAfterPropagation_RestoresTheOverrideValue()
        {
            // 値 1 の上書き(テンプレートも 1)を Revert → テンプレートを 9 へ(伝播で 9)→ Revert を Undo。
            // 期待: 上書きの値 1 が戻る。旧: 記録だけが戻り、値は伝播後の 9 のまま上書きとして焼き付いた。
            var f = new Fixture(v => v.Fields["_x"] = new ScalarValue(1f));
            f.Edit(v => v.Fields["_x"] = new ScalarValue(5f));
            f.Edit(v => v.Fields["_x"] = new ScalarValue(1f));
            f.Extension.Revert(f.Doc, f.ComponentLink, "_x", () => { });
            f.ChangeTemplate(v => v.Fields["_x"] = new ScalarValue(9f));
            Assert.Equal(9.0, ReadFloat(f.Component, "_x"), 3);

            f.Undo.Undo();

            Assert.True(f.Overridden("_x"));
            Assert.Equal(1.0, ReadFloat(f.Component, "_x"), 3);

            f.Undo.Redo();
            Assert.False(f.Overridden("_x"));
            Assert.Equal(9.0, ReadFloat(f.Component, "_x"), 3);
        }

        [Fact]
        public void RevertWithoutValueChange_Undo_ObserverFailureDoesNotFaultHistory()
        {
            // 値の書き戻しで文書の観測者が例外を投げても、履歴は止まらず、記録・値・カーソルが揃う(観測者のエラーとして報告)。
            var f = new Fixture(v => v.Fields["_x"] = new ScalarValue(1f));
            f.Edit(v => v.Fields["_x"] = new ScalarValue(5f));
            f.Edit(v => v.Fields["_x"] = new ScalarValue(1f));
            f.Extension.Revert(f.Doc, f.ComponentLink, "_x", () => { });
            f.ChangeTemplate(v => v.Fields["_x"] = new ScalarValue(9f));
            int applied = f.Undo.AppliedCount;
            bool fail = true;
            f.Doc.Changed += batch =>
            {
                if (fail && batch.FromDerived)
                {
                    throw new InvalidOperationException("observer");
                }
            };

            f.Undo.Undo();
            fail = false;

            Assert.False(f.Undo.IsFaulted);
            Assert.NotEmpty(f.Undo.ObserverErrors);
            Assert.Equal(applied - 1, f.Undo.AppliedCount);
            Assert.True(f.Overridden("_x"));
            Assert.Equal(1.0, ReadFloat(f.Component, "_x"), 3);
            Assert.True(f.Undo.CanRedo);
        }

        [Fact]
        public void RevertWithoutValueChange_InsideATransaction_SurvivesCommit()
        {
            // トランザクションの中の Revert(値は書かない)が、コミットで空の記録として消えて取り消されない。
            var f = new Fixture(v => v.Fields["_x"] = new ScalarValue(1f));
            f.Edit(v => v.Fields["_x"] = new ScalarValue(5f));
            f.Edit(v => v.Fields["_x"] = new ScalarValue(1f));
            using (IUndoTransaction transaction = f.Undo.BeginTransaction("Revert"))
            {
                f.Extension.Revert(f.Doc, f.ComponentLink, "_x", () => { });
                transaction.Commit();
            }

            Assert.False(f.Overridden("_x"));
            Assert.DoesNotContain(f.Saved(), r => r.Field == "_x");
            f.Undo.Undo();
            Assert.True(f.Overridden("_x"));
        }

        [Theory]
        [InlineData(true)]
        [InlineData(false)]
        public void EditThenRevert_InOneTransaction_UndoOrRollbackRestoresTheEarlierOverride(bool commitThenUndo)
        {
            // 上書き x=2(テンプレート 1)→ 1 つのトランザクションで x=1 へ編集 → 同値の Revert。Undo / Rollback で x=2 の上書きへ戻る
            // (Revert の書き戻しが、同じ単位で先に戻した編集の値を後から踏まない)。
            var f = new Fixture(v => v.Fields["_x"] = new ScalarValue(1f));
            f.Edit(v => v.Fields["_x"] = new ScalarValue(2f));
            using (IUndoTransaction transaction = f.Undo.BeginTransaction("Edit and revert"))
            {
                f.Edit(v => v.Fields["_x"] = new ScalarValue(1f));
                f.Extension.Revert(f.Doc, f.ComponentLink, "_x", () => { });
                if (commitThenUndo)
                {
                    transaction.Commit();
                }
            }
            if (commitThenUndo)
            {
                Assert.False(f.Overridden("_x"));
                f.Undo.Undo();
            }

            Assert.True(f.Overridden("_x"));
            Assert.Equal(2.0, ReadFloat(f.Component, "_x"), 3);
            Assert.Contains(f.Saved(), r => r.Field == "_x" && r.ValueJson == "2");
        }

        [Fact]
        public void ScrubBackToTheOriginalValue_LeavesNoOverride_AndDoesNotLeakIntoTheNextEdit()
        {
            // 1 → 5 → 1 と戻したジェスチャは履歴から消える(A → B → A)。その途中で付いた記録も消え、次の操作の Undo に混ざらない。
            var f = new Fixture(v => { v.Fields["_x"] = new ScalarValue(1f); v.Fields["_y"] = new ScalarValue(1f); });
            using (IUndoTransaction gesture = f.Undo.BeginTransaction("Scrub", coalesce: true))
            {
                f.Edit(v => v.Fields["_x"] = new ScalarValue(5f));
                f.Edit(v => v.Fields["_x"] = new ScalarValue(1f));
                gesture.Commit();
            }
            Assert.False(f.Overridden("_x"));

            f.Edit(v => v.Fields["_y"] = new ScalarValue(7f));
            f.Undo.Undo(); // y の編集だけを取り消す
            Assert.False(f.Overridden("_y"));
            Assert.False(f.Overridden("_x"));
        }

        [Fact]
        public void Cook_ResolvesParentsInsideLaterPlacements()
        {
            // A(先に配置)を B の中のエンティティの下へ動かして保存 → cook(MaterializeLevel)でも A は B の中に繋がる。
            TypeRegistry schema = BuildSchema();
            var factory = new EntityFactory(schema);
            var source = new Source();
            var id = new AssetId(1, 0);
            source.Set(id, MakeTemplate(factory, _ => { }));
            var level = new LevelAsset { Name = "L" };
            var data = new PrefabExtensionData { FormatVersion = PrefabExtensionData.CurrentFormatVersion, InstanceIdHighWater = 2 };
            data.Instances.Add(new PrefabInstanceRecord
            {
                InstanceId = 1, PrefabLow = id.Low, PrefabHigh = id.High, ParentTargetPath = "2/1", Index = 0,
            });
            data.Instances.Add(new PrefabInstanceRecord { InstanceId = 2, PrefabLow = id.Low, PrefabHigh = id.High, Index = 0 });
            level.Extensions.Add(new DocumentExtensionRecord
            {
                Kind = PrefabLevelExtension.ExtensionKind, Data = new FieldTaggedSerializer().SerializeRuntime(data),
            });

            ulong nextEntity = 100;
            ulong nextComponent = 100;
            PrefabMergeResult merged = new PrefabMerger(source, factory).MaterializeLevel(
                level, () => new EntityId(++nextEntity), () => new ComponentId(++nextComponent));

            Assert.Empty(merged.Errors);
            Entity outer = Assert.Single(merged.Roots); // A はルートに落ちない
            Entity inner = Assert.Single(outer.Children);
            Assert.Equal("Root", inner.Name);
        }

        [Fact]
        public void Cook_ReportsParentCycle_AndKeepsBothPlacements()
        {
            // A の親が B の中、B の親が A の中(壊れた保存データ)。差し込むと両方がルートから外れて黙って消えるので、
            // ルートに残して合成エラーにする。
            TypeRegistry schema = BuildSchema();
            var factory = new EntityFactory(schema);
            var source = new Source();
            var id = new AssetId(1, 0);
            source.Set(id, MakeTemplate(factory, _ => { }));
            var level = new LevelAsset { Name = "L" };
            var data = new PrefabExtensionData { FormatVersion = PrefabExtensionData.CurrentFormatVersion, InstanceIdHighWater = 2 };
            data.Instances.Add(new PrefabInstanceRecord
            {
                InstanceId = 1, PrefabLow = id.Low, PrefabHigh = id.High, ParentTargetPath = "2/1", Index = 0,
            });
            data.Instances.Add(new PrefabInstanceRecord
            {
                InstanceId = 2, PrefabLow = id.Low, PrefabHigh = id.High, ParentTargetPath = "1/1", Index = 0,
            });
            level.Extensions.Add(new DocumentExtensionRecord
            {
                Kind = PrefabLevelExtension.ExtensionKind, Data = new FieldTaggedSerializer().SerializeRuntime(data),
            });

            ulong next = 100;
            PrefabMergeResult merged = new PrefabMerger(source, factory).MaterializeLevel(
                level, () => new EntityId(++next), () => new ComponentId(++next));

            Assert.Contains(merged.Errors, e => e.Contains("循環", StringComparison.Ordinal));
            Assert.NotEmpty(merged.Roots);
            int total = 0;
            void Count(Entity e) { total++; foreach (Entity c in e.Children) { Count(c); } }
            foreach (Entity root in merged.Roots) { Count(root); }
            Assert.Equal(2, total); // どちらの配置も消えない
        }

        [Fact]
        public void Cook_ReportsCorruptComponentValues()
        {
            // 壊れた保存値を黙って既定値で読んで cook へ進めない(合成エラー = cook は失敗する)。
            TypeRegistry schema = BuildSchema();
            var factory = new EntityFactory(schema);
            var source = new Source();
            var id = new AssetId(1, 0);
            var prefab = new PrefabAsset { Name = "Broken" }; // スキーマを結ばない = Persisted は与えた DTO のまま
            prefab.Persisted = new List<EntityRecord>
            {
                new()
                {
                    Id = 1, Name = "Root",
                    Components = { new ComponentRecord { Id = 1, TypeName = "DataComponent", Fields = new byte[] { 0xFF, 0x01, 0x02, 0x03, 0x04 } } },
                },
            };
            source.Set(id, prefab);
            var level = new LevelAsset { Name = "L" };
            var data = new PrefabExtensionData { FormatVersion = PrefabExtensionData.CurrentFormatVersion, InstanceIdHighWater = 1 };
            data.Instances.Add(new PrefabInstanceRecord { InstanceId = 1, PrefabLow = id.Low, PrefabHigh = id.High });
            level.Extensions.Add(new DocumentExtensionRecord
            {
                Kind = PrefabLevelExtension.ExtensionKind, Data = new FieldTaggedSerializer().SerializeRuntime(data),
            });

            ulong next = 100;
            PrefabMergeResult merged = new PrefabMerger(source, factory).MaterializeLevel(
                level, () => new EntityId(++next), () => new ComponentId(++next));

            Assert.Contains(merged.Errors, e => e.Contains("壊れています", StringComparison.Ordinal));
        }
    }
}
