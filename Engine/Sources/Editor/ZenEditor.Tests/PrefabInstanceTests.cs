using System;
using System.Collections.Generic;
using System.Linq;
using Xunit;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Serialization;
using ZenEditor.Core.Services;
using ZenEditor.UndoRedo;
using ZenEditor.Prefab;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Entities;

namespace ZenEditor.Tests
{
    /// <summary>
    /// Prefab インスタンス(P1)の中核。
    ///
    /// 貫く規約: **インスタンスはマージ結果を保存しない。参照 + 疎な差分だけを保存する。**
    /// これが守られている限り、テンプレート更新の伝播は「作り直して差分を再適用」で済む。
    /// </summary>
    public sealed class PrefabInstanceTests
    {
        private sealed class FakeSource : IPrefabSource
        {
            private readonly Dictionary<AssetId, PrefabAsset> _prefabs = new();

            public void Add(AssetId id, PrefabAsset prefab) => _prefabs[id] = prefab;

            public PrefabAsset? Load(AssetId id) => _prefabs.TryGetValue(id, out PrefabAsset? p) ? p : null;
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
                    new Property { Name = "_z", Type = ZnTypeRef.Float },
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
            var light = new ZnClass
            {
                Id = "LightComponent",
                Name = "LightComponent",
                BaseId = "EntityComponent",
                Fields = new[] { new Property { Name = "_intensity", Type = ZnTypeRef.Float } },
            };
            return new TypeRegistry("test", new ZnType[] { vector3, component, transform, light });
        }

        /// <summary>ルート 1 個(TransformComponent 付き。_x = 1)+ 子 1 個 のテンプレート。</summary>
        private static PrefabAsset MakeTemplate(EntityFactory factory)
        {
            var prefab = new PrefabAsset { Name = "Enemy" };
            prefab.BindSchema(factory.Registry);

            var root = new Entity("Root") { Id = new EntityId(1) };
            ComponentInstance transform = factory.CreateComponent("TransformComponent")!;
            transform.Id = new ComponentId(1);
            SetX(transform, 1.0f);
            root.AddComponent(transform);

            var child = new Entity("Child") { Id = new EntityId(2) };
            ComponentInstance childTransform = factory.CreateComponent("TransformComponent")!;
            childTransform.Id = new ComponentId(2);
            child.AddComponent(childTransform);
            root.Children.Add(child);

            prefab.Entities.Add(root);
            return prefab;
        }

        private static void SetX(ComponentInstance component, float x) =>
            ((StructValue)component.Values.Field("_translation")!).Fields["_x"] = new ScalarValue(x);

        private static double GetX(ComponentInstance component) =>
            ((ScalarValue)((StructValue)component.Values.Field("_translation")!).Field("_x")!).AsDouble();

        private sealed class Fixture
        {
            public Fixture()
            {
                Registry = BuildSchema();
                Factory = new EntityFactory(Registry);
                Source = new FakeSource();
                PrefabId = new AssetId(1, 0);
                Source.Add(PrefabId, MakeTemplate(Factory));
            }

            public TypeRegistry Registry { get; }
            public EntityFactory Factory { get; }
            public FakeSource Source { get; }
            public AssetId PrefabId { get; }

            public PrefabLevelExtension NewExtension() => new(Source, Factory);

            public (EntityDocument doc, LevelAsset level, PrefabLevelExtension ext) NewLevel()
            {
                var level = new LevelAsset { Name = "L" };
                level.BindSchema(Registry);
                PrefabLevelExtension ext = NewExtension();
                var doc = new EntityDocument(level, new UndoRedoHistory(), new[] { ext });
                return (doc, level, ext);
            }

            /// <summary>保存 → 読込(レベルの往復)。拡張は作り直す(セッション跨ぎと同じ条件)。</summary>
            public (EntityDocument doc, LevelAsset level, PrefabLevelExtension ext) RoundTrip(
                EntityDocument doc, LevelAsset level)
            {
                doc.Session.PrepareForSave();
                byte[] bytes = new FieldTaggedSerializer().SerializeRuntime(level);
                var loaded = (LevelAsset)new FieldTaggedSerializer().DeserializeRuntime(bytes, typeof(LevelAsset));
                LevelPersistence.Hydrate(loaded, Factory);
                PrefabLevelExtension ext = NewExtension();
                return (new EntityDocument(loaded, new UndoRedoHistory(), new[] { ext }), loaded, ext);
            }
        }

        private static Entity DerivedRoot(LevelAsset level) =>
            level.Entities.Single(e => e.DerivedFrom is PrefabLink);

        [Fact]
        public void Instantiate_MaterializesTemplate_AsDerivedEntities()
        {
            var fixture = new Fixture();
            (EntityDocument doc, LevelAsset level, PrefabLevelExtension ext) = fixture.NewLevel();

            ext.Instantiate(doc, fixture.PrefabId, EntityId.None, 0);

            Entity root = DerivedRoot(level);
            Assert.Equal("Root", root.Name);
            Assert.Equal(1.0, GetX(root.Components.Single()), 3);

            // 子まで実体化され、索引にも入っている(SceneSync/選択が効く)。
            Entity child = Assert.Single(root.Children);
            Assert.Equal("Child", child.Name);
            Assert.True(doc.Index.TryGetEntity(child.Id, out _));

            // 派生には必ずマーカが付く(= 永続化されない印)。
            Assert.All(new[] { root, child }, e => Assert.IsType<PrefabLink>(e.DerivedFrom));
        }

        [Fact]
        public void Save_StoresReferenceAndOverridesOnly_NotTheMergedTree()
        {
            var fixture = new Fixture();
            (EntityDocument doc, LevelAsset level, PrefabLevelExtension ext) = fixture.NewLevel();
            ext.Instantiate(doc, fixture.PrefabId, EntityId.None, 0);

            SetX(DerivedRoot(level).Components.Single(), 42.0f); // インスタンス側の上書き

            doc.Session.PrepareForSave();

            // ① 永続ツリーにマージ結果が入っていない。
            Assert.Empty(level.Persisted);

            // ② ブロブには参照 + 上書きだけ。
            PrefabExtensionData data = PrefabLevelExtension.Read(level);
            PrefabInstanceRecord instance = Assert.Single(data.Instances);
            Assert.Equal(fixture.PrefabId, instance.Prefab);
            PropertyOverrideRecord over = Assert.Single(instance.Properties);
            Assert.Equal("_translation._x", over.Field); // 葉の粒度
            Assert.Empty(instance.AddedEntities);
            Assert.Empty(instance.RemovedEntities);
        }

        [Fact]
        public void RoundTrip_RestoresValueOverride_AndKeepsTemplateValuesElsewhere()
        {
            var fixture = new Fixture();
            (EntityDocument doc, LevelAsset level, PrefabLevelExtension ext) = fixture.NewLevel();
            ext.Instantiate(doc, fixture.PrefabId, EntityId.None, 0);
            SetX(DerivedRoot(level).Components.Single(), 42.0f);

            (EntityDocument reopened, LevelAsset loaded, _) = fixture.RoundTrip(doc, level);

            Entity root = DerivedRoot(loaded);
            Assert.Equal(42.0, GetX(root.Components.Single()), 3);       // 上書きが復元される
            Assert.Equal(0.0, GetX(root.Children.Single().Components.Single()), 3); // 触っていない方はテンプレート値
            Assert.True(reopened.Index.TryGetEntity(root.Id, out _));
        }

        [Fact]
        public void RoundTrip_RestoresStructuralOverrides()
        {
            var fixture = new Fixture();
            (EntityDocument doc, LevelAsset level, PrefabLevelExtension ext) = fixture.NewLevel();
            ext.Instantiate(doc, fixture.PrefabId, EntityId.None, 0);

            Entity root = DerivedRoot(level);
            Entity child = root.Children.Single();

            // 追加: ルートへ LightComponent。
            ComponentInstance light = fixture.Factory.CreateComponent("LightComponent")!;
            light.Id = doc.AllocateComponentId();
            light.Values.Fields["_intensity"] = new ScalarValue(7.0f);
            doc.ApplyLocalChange(new AddComponentChange(root.Id, light));

            // 削除: テンプレート由来の子エンティティ。
            doc.ApplyLocalChange(new DeleteEntity(child.Id));

            (_, LevelAsset loaded, _) = fixture.RoundTrip(doc, level);

            Entity reloadedRoot = DerivedRoot(loaded);
            Assert.Empty(reloadedRoot.Children); // 削除が保たれる
            ComponentInstance added = reloadedRoot.Components.Single(c => c.Type.Name == "LightComponent");
            Assert.Equal(7.0, ((ScalarValue)added.Values.Field("_intensity")!).AsDouble(), 3);
            Assert.Null(added.DerivedFrom); // 追加はテンプレート由来ではない
        }

        [Fact]
        public void ReMerge_KeepsSameIds_ForSameTargets()
        {
            var fixture = new Fixture();
            (EntityDocument doc, LevelAsset level, PrefabLevelExtension ext) = fixture.NewLevel();
            ext.Instantiate(doc, fixture.PrefabId, EntityId.None, 0);

            Entity root = DerivedRoot(level);
            var before = (Root: root.Id, Child: root.Children.Single().Id, Component: root.Components.Single().Id);

            // 同一ドキュメントで作り直す(= テンプレート更新の伝播で起きること)。
            PrefabInstanceRecord instance = ext.Instances(doc).Single();
            var merger = new PrefabMerger(fixture.Source, fixture.Factory);
            PrefabMergeResult remerged = merger.Materialize(
                instance, doc.AllocateEntityId, doc.AllocateComponentId,
                ext.EntityIdsFor(doc, instance.InstanceId), ext.ComponentIdsFor(doc, instance.InstanceId));

            Entity newRoot = remerged.Roots.Single();
            Assert.Equal(before.Root, newRoot.Id);
            Assert.Equal(before.Child, newRoot.Children.Single().Id);
            Assert.Equal(before.Component, newRoot.Components.Single().Id);
        }

        [Fact]
        public void Nested_Prefab_IsExpanded_AndOuterOverrideReachesInside()
        {
            var fixture = new Fixture();

            // 外側 Prefab: 自分のルート(id 10)+ 内側 Prefab のインスタンス(instance id 5)。
            var outer = new PrefabAsset { Name = "Outer" };
            outer.BindSchema(fixture.Registry);
            outer.Entities.Add(new Entity("OuterRoot") { Id = new EntityId(10) });
            var nested = new PrefabInstanceRecord
            {
                InstanceId = 5,
                PrefabLow = fixture.PrefabId.Low,
                PrefabHigh = fixture.PrefabId.High,
                ParentEntityId = 10, // 外側のルート配下(prefab 内の永続エンティティ)
            };
            outer.Extensions.Add(new DocumentExtensionRecord
            {
                Kind = PrefabLevelExtension.ExtensionKind,
                Data = new FieldTaggedSerializer().SerializeRuntime(
                    new PrefabExtensionData { Instances = { nested } }),
            });
            var outerId = new AssetId(2, 0);
            fixture.Source.Add(outerId, outer);

            (EntityDocument doc, LevelAsset level, PrefabLevelExtension ext) = fixture.NewLevel();
            ext.Instantiate(doc, outerId, EntityId.None, 0);

            Entity outerRoot = DerivedRoot(level);
            Assert.Equal("OuterRoot", outerRoot.Name);
            Entity innerRoot = Assert.Single(outerRoot.Children);
            Assert.Equal("Root", innerRoot.Name); // 内側 Prefab が展開されている

            // ネストの中のノードは "5/1" のようなパスで指される(外側インスタンスの所有物)。
            var link = (PrefabLink)innerRoot.DerivedFrom!;
            Assert.Equal("5/1", link.Target.Path);

            // 外側インスタンスの上書きが、ネストの内側まで届く。
            SetX(innerRoot.Components.Single(), 99.0f);
            (_, LevelAsset loaded, _) = fixture.RoundTrip(doc, level);
            Entity reloadedInner = DerivedRoot(loaded).Children.Single();
            Assert.Equal(99.0, GetX(reloadedInner.Components.Single()), 3);
        }

        [Fact]
        public void CyclicPrefab_IsDetected_AndDoesNotHang()
        {
            var fixture = new Fixture();

            // 自分自身をネストする Prefab。
            var selfId = new AssetId(3, 0);
            var self = new PrefabAsset { Name = "Self" };
            self.BindSchema(fixture.Registry);
            self.Entities.Add(new Entity("SelfRoot") { Id = new EntityId(1) });
            self.Extensions.Add(new DocumentExtensionRecord
            {
                Kind = PrefabLevelExtension.ExtensionKind,
                Data = new FieldTaggedSerializer().SerializeRuntime(new PrefabExtensionData
                {
                    Instances =
                    {
                        new PrefabInstanceRecord { InstanceId = 1, PrefabLow = selfId.Low, PrefabHigh = selfId.High },
                    },
                }),
            });
            fixture.Source.Add(selfId, self);

            var merger = new PrefabMerger(fixture.Source, fixture.Factory);
            ulong next = 0;
            PrefabMergeResult result = merger.Materialize(
                new PrefabInstanceRecord { InstanceId = 1, PrefabLow = selfId.Low, PrefabHigh = selfId.High },
                () => new EntityId(++next),
                () => new ComponentId(++next));

            Assert.Single(result.Roots);                 // 1 段目は展開される
            Assert.NotEmpty(result.Errors);              // 循環は検出されて報告される
            Assert.Contains("循環", result.Errors[0]);
        }
    }
}
