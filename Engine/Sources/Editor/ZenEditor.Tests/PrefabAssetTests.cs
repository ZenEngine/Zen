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
    /// Prefab 資産(P0b)。レベルと**同じ** DTO / hydrate / capture / 編集機構に乗ることの確認。
    /// Prefab 専用の永続化経路を作っていないので、往復はレベルと同じ性質を持つ。
    /// </summary>
    public sealed class PrefabAssetTests
    {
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
            var component = new ZnClass
            {
                Id = "EntityComponent",
                Name = "EntityComponent",
                Fields = System.Array.Empty<Property>(),
            };
            var transform = new ZnClass
            {
                Id = "TransformComponent",
                Name = "TransformComponent",
                BaseId = "EntityComponent",
                Fields = new[] { new Property { Name = "_translation", Type = ZnTypeRef.Struct("Vector3f") } },
            };
            return new TypeRegistry("test", new ZnType[] { vector3, component, transform });
        }

        [Fact]
        public void WireTypeId_MatchesRuntimeResPrefab()
        {
            // ランタイムの ResPrefab::kTypeId('PRFB')と一致していないと、
            // ContentBrowser の振り分けもリソース型の解決も成立しない。
            Assert.Equal(AssetTypeId.Hash("Zen.Prefab"), AssetTypeId.Of(typeof(PrefabAsset)));
        }

        [Fact]
        public void Factory_CreatesSingleRoot_WithDefaultComponent()
        {
            var factory = new EntityFactory(BuildSchema());
            var prefab = (PrefabAsset)new PrefabFactory(factory).Create(null);

            Entity root = Assert.Single(prefab.Entities);
            Assert.Equal("Root", root.Name);
            Assert.Equal("TransformComponent", Assert.Single(root.Components).Type.Name);

            // schema が bind 済み = Persisted getter が実体から Capture する(保存で消えない)。
            EntityRecord persisted = Assert.Single(prefab.Persisted);
            Assert.Equal("Root", persisted.Name);
        }

        [Fact]
        public void SaveAndLoad_RoundTripsThroughSameEntityDocumentPath()
        {
            TypeRegistry schema = BuildSchema();
            var factory = new EntityFactory(schema);

            // オーサリング: Prefab を作り、ルートに子エンティティを足す(編集は EntityDocument 経由)。
            var prefab = (PrefabAsset)new PrefabFactory(factory).Create(null);
            var undo = new UndoRedoHistory();
            var doc = new EntityDocument(prefab, undo);
            EntityId root = prefab.Entities.Single().Id;

            var child = new Entity("Child") { Id = doc.AllocateEntityId() };
            ComponentInstance childComponent = factory.CreateComponent("TransformComponent")!;
            childComponent.Id = doc.AllocateComponentId();
            child.AddComponent(childComponent);
            doc.ApplyLocalChange(new CreateEntity(child, root, 0));

            var translation = (StructValue)childComponent.Values.Field("_translation")!;
            translation.Fields["_x"] = new ScalarValue(3.0f);

            // 保存 → 読込(レベルと同じ tagged serializer + Hydrate)。
            doc.Session.PrepareForSave();
            byte[] bytes = new FieldTaggedSerializer().SerializeRuntime(prefab);
            var loaded = (PrefabAsset)new FieldTaggedSerializer().DeserializeRuntime(bytes, typeof(PrefabAsset));
            EntityAssetPersistence.Hydrate(loaded, factory);
            var reopened = new EntityDocument(loaded, new UndoRedoHistory());

            Entity loadedRoot = Assert.Single(loaded.Entities);
            Entity loadedChild = Assert.Single(loadedRoot.Children);
            Assert.Equal("Child", loadedChild.Name);
            Assert.Equal(3.0,
                ((ScalarValue)((StructValue)loadedChild.Components.Single().Values.Field("_translation")!)
                    .Field("_x")!).AsDouble(), 3);

            // 索引も id 採番も再構築されている(レベルと同じ document 機構)。
            Assert.True(reopened.Index.TryGetEntity(loadedChild.Id, out _));
            Assert.Empty(loaded.Extensions); // ネスト(拡張)はまだ使っていない
        }
    }
}
