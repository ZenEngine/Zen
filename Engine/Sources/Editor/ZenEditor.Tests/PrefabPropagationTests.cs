using System;
using System.Collections.Generic;
using System.Linq;
using Xunit;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.UndoRedo;
using ZenEditor.Prefab;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Entities;

namespace ZenEditor.Tests
{
    /// <summary>
    /// テンプレート更新の伝播(P2)。**レベルを開き直さずに**配置済みインスタンスへ反映されること、
    /// そしてインスタンス側の上書きが生き残ることを確認する。
    /// </summary>
    public sealed class PrefabPropagationTests
    {
        private sealed class MutableSource : IPrefabSource
        {
            private readonly Dictionary<AssetId, PrefabAsset> _prefabs = new();

            public int LoadCount { get; private set; }

            public void Set(AssetId id, PrefabAsset prefab) => _prefabs[id] = prefab;

            public PrefabAsset? Load(AssetId id)
            {
                LoadCount++;
                return _prefabs.TryGetValue(id, out PrefabAsset? p) ? p : null;
            }

            public void Invalidate(AssetId id)
            {
            }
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

        private static void Set(ComponentInstance c, string axis, float v) =>
            ((StructValue)c.Values.Field("_translation")!).Fields[axis] = new ScalarValue(v);

        private static double Get(ComponentInstance c, string axis) =>
            ((ScalarValue)((StructValue)c.Values.Field("_translation")!).Field(axis)!).AsDouble();

        /// <summary>ルート(TransformComponent。_x=1,_y=1)だけのテンプレート。</summary>
        private static PrefabAsset MakeTemplate(EntityFactory factory, float x, float y)
        {
            var prefab = new PrefabAsset { Name = "T" };
            prefab.BindSchema(factory.Registry);
            var root = new Entity("Root") { Id = new EntityId(1) };
            ComponentInstance transform = factory.CreateComponent("TransformComponent")!;
            transform.Id = new ComponentId(1);
            Set(transform, "_x", x);
            Set(transform, "_y", y);
            root.AddComponent(transform);
            prefab.Entities.Add(root);
            return prefab;
        }

        private static Entity DerivedRoot(LevelAsset level) =>
            level.Entities.Single(e => e.DerivedFrom is PrefabLink);

        [Fact]
        public void Propagate_UpdatesInstances_WithoutReopening_AndKeepsOverrides()
        {
            TypeRegistry schema = BuildSchema();
            var factory = new EntityFactory(schema);
            var source = new MutableSource();
            var id = new AssetId(1, 0);
            source.Set(id, MakeTemplate(factory, x: 1.0f, y: 1.0f));

            var level = new LevelAsset { Name = "L" };
            level.BindSchema(schema);
            var extension = new PrefabLevelExtension(source, factory);
            var doc = new EntityDocument(level, new UndoRedoHistory(), new[] { extension });
            extension.Instantiate(doc, id, EntityId.None, 0);

            // インスタンス側で _y だけ上書きする。
            ComponentInstance live = DerivedRoot(level).Components.Single();
            Set(live, "_y", 50.0f);
            EntityId idBefore = DerivedRoot(level).Id;
            doc.ClearDirty();

            // テンプレート側が _x を変えて保存された。
            source.Set(id, MakeTemplate(factory, x: 9.0f, y: 1.0f));
            var batches = new List<SceneChangeBatch>();
            doc.Changed += batches.Add;
            extension.Propagate(doc, id);

            // テンプレートの変更が反映され、インスタンスの上書きは生き残る。
            ComponentInstance updated = DerivedRoot(level).Components.Single();
            Assert.Equal(9.0, Get(updated, "_x"), 3);
            Assert.Equal(50.0, Get(updated, "_y"), 3);

            // id は保たれる(= 選択も Outliner の展開も SceneSync の id マップも壊れない)。
            Assert.Equal(idBefore, DerivedRoot(level).Id);

            // 1 バッチで届き、delete/create ではなく**値の変更**だけ(churn しない)。
            SceneChangeBatch batch = Assert.Single(batches);
            Assert.True(batch.FromDerived);
            Assert.All(batch.Changes, c => Assert.IsType<SetComponentValuesChange>(c));

            // レベルの保存内容(参照 + 上書き)は変わっていないので dirty にならない。
            Assert.False(doc.IsDirty);
        }

        [Fact]
        public void Propagate_AddsAndRemovesEntities_FromTemplate()
        {
            TypeRegistry schema = BuildSchema();
            var factory = new EntityFactory(schema);
            var source = new MutableSource();
            var id = new AssetId(1, 0);
            source.Set(id, MakeTemplate(factory, 0, 0));

            var level = new LevelAsset { Name = "L" };
            level.BindSchema(schema);
            var extension = new PrefabLevelExtension(source, factory);
            var doc = new EntityDocument(level, new UndoRedoHistory(), new[] { extension });
            extension.Instantiate(doc, id, EntityId.None, 0);
            Assert.Empty(DerivedRoot(level).Children);

            // テンプレートに子が増えた。
            PrefabAsset grown = MakeTemplate(factory, 0, 0);
            grown.Entities[0].Children.Add(new Entity("NewChild") { Id = new EntityId(2) });
            source.Set(id, grown);
            extension.Propagate(doc, id);

            Entity child = Assert.Single(DerivedRoot(level).Children);
            Assert.Equal("NewChild", child.Name);
            Assert.True(doc.Index.TryGetEntity(child.Id, out _)); // 索引にも入る(選択・同期が効く)

            // テンプレートから子が消えた。
            source.Set(id, MakeTemplate(factory, 0, 0));
            extension.Propagate(doc, id);

            Assert.Empty(DerivedRoot(level).Children);
            Assert.False(doc.Index.TryGetEntity(child.Id, out _));
        }
    }
}
