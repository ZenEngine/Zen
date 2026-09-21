using System;
using System.Collections.Generic;
using System.Linq;
using Xunit;
using ZenEditor.Core.Assets;
using ZenEditor.Prefab;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Entities;
using ZenEditor.UndoRedo;

namespace ZenEditor.Tests
{
    /// <summary>
    /// 値の上書きは**編集した時点の記録**が真実で、値とテンプレートの比較ではない。
    /// 値をテンプレートと同じに戻しても上書きのまま(明示的な Revert で外れる)・Undo で記録も戻る・
    /// 保存して開き直しても記録が残る、を確認する。
    /// </summary>
    public sealed class PrefabOverrideRecordTests
    {
        private sealed class Source : IPrefabSource
        {
            private readonly Dictionary<AssetId, PrefabAsset> _prefabs = new();

            public void Set(AssetId id, PrefabAsset prefab) => _prefabs[id] = prefab;

            public PrefabAsset? Load(AssetId id) => _prefabs.TryGetValue(id, out PrefabAsset? p) ? p : null;
        }

        /// <summary>詳細パネルのスロット書き込みの代役: 値を書き、履歴の通知の中で「この個体を編集した」と知らせる。</summary>
        private sealed class SlotEdit(EntityDocument document, Entity entity, string axis, float before, float after)
            : IUndoChange, IUndoChangeNotification
        {
            public string Label => "Edit " + axis;
            public bool AffectsContent => true;
            public void Undo() => Write(entity, axis, before);
            public void Redo() => Write(entity, axis, after);
            public void NotifyApplied(UndoOrigin origin) => document.NotifyValuesEdited(new[] { entity.Id });
        }

        private static TypeRegistry BuildSchema()
        {
            var vector3 = new ZnStruct
            {
                Id = "Vector3f",
                Name = "Vector3f",
                Fields = new[]
                {
                    new Property { Name = "_x", Type = ZnTypeRef.Float },
                    new Property { Name = "_y", Type = ZnTypeRef.Float },
                },
            };
            var component = new ZnClass { Id = "EntityComponent", Name = "EntityComponent", Fields = Array.Empty<Property>() };
            var transform = new ZnClass
            {
                Id = "TransformComponent",
                Name = "TransformComponent",
                BaseId = "EntityComponent",
                Fields = new[] { new Property { Name = "_translation", Type = ZnTypeRef.Struct("Vector3f") } },
            };
            return new TypeRegistry("test", new ZnType[] { vector3, component, transform });
        }

        private static void Write(Entity entity, string axis, float v) =>
            ((StructValue)entity.Components.Single().Values.Field("_translation")!).Fields[axis] = new ScalarValue(v);

        private static double Read(Entity entity, string axis) =>
            ((ScalarValue)((StructValue)entity.Components.Single().Values.Field("_translation")!).Field(axis)!).AsDouble();

        private static PrefabAsset MakeTemplate(EntityFactory factory, float x, float y)
        {
            var prefab = new PrefabAsset { Name = "T" };
            prefab.BindSchema(factory.Registry);
            var root = new Entity("Root") { Id = new EntityId(1) };
            ComponentInstance transform = factory.CreateComponent("TransformComponent")!;
            transform.Id = new ComponentId(1);
            root.AddComponent(transform);
            Write(root, "_x", x);
            Write(root, "_y", y);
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
            public UndoRedoHistory Undo { get; } = new();
            public PrefabLevelExtension Extension { get; }
            public EntityDocument Doc { get; }

            public Fixture()
            {
                Factory = new EntityFactory(Schema);
                Source.Set(Id, MakeTemplate(Factory, x: 1.0f, y: 1.0f));
                Level.BindSchema(Schema);
                Extension = new PrefabLevelExtension(Source, Factory);
                Doc = new EntityDocument(Level, Undo, new[] { Extension });
                Extension.Instantiate(Doc, Id, EntityId.None, 0);
            }

            public Entity Root => Level.Entities.Single(e => e.DerivedFrom is PrefabLink);

            public PrefabLink ComponentLink => (PrefabLink)Root.Components.Single().DerivedFrom!;

            public bool Overridden(string path) => Extension.IsOverridden(Doc, ComponentLink, path);

            public void Edit(string axis, float value) =>
                Undo.Execute(new SlotEdit(Doc, Root, axis, (float)Read(Root, axis), value));

            public IReadOnlyList<PropertyOverrideRecord> Saved()
            {
                Doc.Session.PrepareForSave();
                return PrefabLevelExtension.Read(Level).Instances.Single().Properties;
            }
        }

        [Fact]
        public void Edit_RecordsTheLeafPath_AndStructRowSeesIt()
        {
            var f = new Fixture();
            Assert.False(f.Overridden("_translation._x"));

            f.Edit("_x", 5.0f);

            Assert.True(f.Overridden("_translation._x"));
            Assert.True(f.Overridden("_translation"));      // 親の行(Vector3 のインライン編集子)も上書き表示
            Assert.False(f.Overridden("_translation._y"));  // 触っていない成分は上書きではない
        }

        [Fact]
        public void ValueSetBackToTemplate_StaysOverridden_UntilReverted()
        {
            var f = new Fixture();
            f.Edit("_x", 5.0f);
            f.Edit("_x", 1.0f); // テンプレートと同じ値へ手で戻した

            // 記録が真実: 値が同じでも上書きのまま。保存にも載る。
            Assert.True(f.Overridden("_translation._x"));
            PropertyOverrideRecord saved = Assert.Single(f.Saved());
            Assert.Equal("_translation._x", saved.Field);

            // だからテンプレートが変わっても、この成分は付いていかない(上書きした値を保つ)。
            f.Source.Set(f.Id, MakeTemplate(f.Factory, x: 9.0f, y: 3.0f));
            f.Extension.Propagate(f.Doc, f.Id);
            Assert.Equal(1.0, Read(f.Root, "_x"), 3);
            Assert.Equal(3.0, Read(f.Root, "_y"), 3);

            // 明示的に戻す = 記録が外れ、テンプレートの今の値になる。以後の更新も届く。
            f.Extension.Revert(f.Doc, f.ComponentLink, "_translation._x",
                () => f.Edit("_x", 9.0f)); // 詳細パネルの Reset = テンプレート値の書き戻し
            Assert.False(f.Overridden("_translation._x"));
            Assert.Empty(f.Saved());

            f.Source.Set(f.Id, MakeTemplate(f.Factory, x: 4.0f, y: 3.0f));
            f.Extension.Propagate(f.Doc, f.Id);
            Assert.Equal(4.0, Read(f.Root, "_x"), 3);
        }

        [Fact]
        public void Revert_WithoutValueChange_StillDropsTheRecord()
        {
            var f = new Fixture();
            f.Edit("_x", 5.0f);
            f.Edit("_x", 1.0f);
            Assert.True(f.Overridden("_translation._x"));

            // 値は既にテンプレートと同じ = 書き戻しは何も書かない(履歴にも積まれない)。記録だけ外れる。
            f.Extension.Revert(f.Doc, f.ComponentLink, "_translation", () => { });

            Assert.False(f.Overridden("_translation"));
            Assert.Empty(f.Saved());
        }

        [Fact]
        public void UndoRedo_MovesTheRecordTogetherWithTheValue()
        {
            var f = new Fixture();
            f.Edit("_x", 5.0f);
            Assert.True(f.Overridden("_translation._x"));

            f.Undo.Undo(); // 上書きした編集を取り消した = 上書きも無かったことに
            Assert.Equal(1.0, Read(f.Root, "_x"), 3);
            Assert.False(f.Overridden("_translation._x"));
            Assert.Empty(f.Saved());

            f.Undo.Redo();
            Assert.True(f.Overridden("_translation._x"));

            // Revert の Undo は記録を戻す(値も上書き値へ戻る)。
            f.Extension.Revert(f.Doc, f.ComponentLink, "_translation._x", () => f.Edit("_x", 1.0f));
            Assert.False(f.Overridden("_translation._x"));
            f.Undo.Undo();
            Assert.Equal(5.0, Read(f.Root, "_x"), 3);
            Assert.True(f.Overridden("_translation._x"));
        }

        [Fact]
        public void Record_SurvivesSaveAndReopen_EvenWhenValueEqualsTemplate()
        {
            var f = new Fixture();
            f.Edit("_x", 5.0f);
            f.Edit("_x", 1.0f);
            f.Doc.Session.PrepareForSave();

            // 開き直し(同じアセットに新しいドキュメント)。記録はブロブから種がまかれる。
            var extension = new PrefabLevelExtension(f.Source, f.Factory);
            var reopened = new EntityDocument(f.Level, new UndoRedoHistory(), new[] { extension });
            Entity root = f.Level.Entities.Single(e => e.DerivedFrom is PrefabLink);
            var link = (PrefabLink)root.Components.Single().DerivedFrom!;

            Assert.True(extension.IsOverridden(reopened, link, "_translation._x"));
            Assert.False(extension.IsOverridden(reopened, link, "_translation._y"));
        }

        [Fact]
        public void EditsThatBypassTheRecord_ArePickedUpAtSave()
        {
            var f = new Fixture();
            Write(f.Root, "_y", 50.0f); // 通知なしの直接書き込み(スクリプト等)

            PropertyOverrideRecord saved = Assert.Single(f.Saved());
            Assert.Equal("_translation._y", saved.Field);
            Assert.True(f.Overridden("_translation._y")); // 拾った時点で記録にも載る
        }
    }
}
