using System.Linq;
using Xunit;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.UndoRedo;
using ZenEditor.Reflection.Entities;
using ZenEditor.Reflection.Schema;

namespace ZenEditor.Tests
{
    /// <summary>
    /// <see cref="EntityComponentAdder"/>(詳細パネル上部の Add Component の実体。レベル / Prefab 共通)の検証。
    /// requires(RequireComponent)の文書側解決と「1 エンティティ 1 型」の拒否が対象。
    /// </summary>
    public sealed class EntityComponentAdderTests
    {
        private const string Json = """
        { "schemaVersion":1, "types":[
          { "name":"EntityComponent", "id":1, "category":"record", "fields":[] },
          { "name":"TransformComponent", "id":2, "category":"record", "super":"EntityComponent",
            "disallowMultiple":true, "fields":[] },
          { "name":"LightComponent", "id":3, "category":"record", "super":"EntityComponent",
            "requires":["TransformComponent"], "fields":[] },
          { "name":"PointLightComponent", "id":4, "category":"record", "super":"LightComponent", "fields":[] },
          { "name":"CameraArmComponent", "id":5, "category":"record", "super":"TransformComponent", "fields":[] }
        ] }
        """;

        private static (EntityDocument doc, Entity entity, EntityFactory factory) NewDoc()
        {
            var doc = new EntityDocument(new LevelAsset { Name = "L" }, new UndoRedoHistory());
            EntityId id = doc.AllocateEntityId();
            doc.ApplyLocalChange(new CreateEntity(id, EntityId.None, 0, "E"));
            var factory = new EntityFactory(ReflectionSchemaLoader.LoadFromJson(Json));
            return (doc, doc.GetEntity(id), factory);
        }

        [Fact]
        public void Add_ResolvesRequires_DependencyFirst()
        {
            (EntityDocument doc, Entity entity, EntityFactory factory) = NewDoc();

            ComponentInstance? added = EntityComponentAdder.Add(doc, entity, factory, "LightComponent");

            Assert.NotNull(added);
            // requires(Transform)が先・本体(Light)が後。両方 id 採番 + 索引済み。
            Assert.Equal(new[] { "TransformComponent", "LightComponent" },
                entity.Components.Select(c => c.Type.Name));
            Assert.All(entity.Components, c => Assert.True(c.Id.IsValid));
            Assert.All(entity.Components, c => Assert.True(doc.Index.TryGetComponent(c.Id, out _)));
            Assert.True(doc.IsDirty);
        }

        [Fact]
        public void Add_SkipsRequires_SatisfiedByExisting()
        {
            (EntityDocument doc, Entity entity, EntityFactory factory) = NewDoc();
            EntityComponentAdder.Add(doc, entity, factory, "TransformComponent");

            EntityComponentAdder.Add(doc, entity, factory, "LightComponent");

            // Transform は既存で充足 → 二重追加しない。
            Assert.Equal(new[] { "TransformComponent", "LightComponent" },
                entity.Components.Select(c => c.Type.Name));
        }

        [Fact]
        public void Add_InheritsRequires_FromBaseChain()
        {
            (EntityDocument doc, Entity entity, EntityFactory factory) = NewDoc();

            // PointLight 自身は requires を宣言しないが、基底(Light)の requires(Transform)を継承する。
            EntityComponentAdder.Add(doc, entity, factory, "PointLightComponent");

            Assert.Equal(new[] { "TransformComponent", "PointLightComponent" },
                entity.Components.Select(c => c.Type.Name));
        }

        [Fact]
        public void Add_SkipsRequires_SatisfiedPolymorphically()
        {
            (EntityDocument doc, Entity entity, EntityFactory factory) = NewDoc();
            EntityComponentAdder.Add(doc, entity, factory, "CameraArmComponent");

            // CameraArm は Transform 派生 → Light の requires(Transform)は多相一致で充足済み。
            EntityComponentAdder.Add(doc, entity, factory, "LightComponent");

            Assert.Equal(new[] { "CameraArmComponent", "LightComponent" },
                entity.Components.Select(c => c.Type.Name));
        }

        [Fact]
        public void Add_AllowsTheSameTypeTwice_AsSeparateIndividuals()
        {
            (EntityDocument doc, Entity entity, EntityFactory factory) = NewDoc();
            ComponentInstance? first = EntityComponentAdder.Add(doc, entity, factory, "LightComponent");

            ComponentInstance? second = EntityComponentAdder.Add(doc, entity, factory, "LightComponent");

            // 同じ Entity に同じ型を複数持てる: 2 個目は別の個体(別のコンポーネント id)。requires は既に満たされているので足さない。
            Assert.NotNull(first);
            Assert.NotNull(second);
            Assert.NotEqual(first!.Id, second!.Id);
            Assert.Equal(new[] { "TransformComponent", "LightComponent", "LightComponent" },
                entity.Components.Select(c => c.Type.Name));
        }

        [Fact]
        public void Add_RejectsSecond_WhenTheTypeDisallowsMultiple_IncludingDerivedTypes()
        {
            (EntityDocument doc, Entity entity, EntityFactory factory) = NewDoc();
            Assert.NotNull(EntityComponentAdder.Add(doc, entity, factory, "TransformComponent"));

            // ZNCLASS(DisallowMultiple) を名乗る型は 1 個まで。派生(CameraArm は Transform の派生)も同じ枠に入る。
            Assert.False(EntityComponentAdder.CanAdd(entity, factory, "TransformComponent"));
            Assert.False(EntityComponentAdder.CanAdd(entity, factory, "CameraArmComponent"));
            Assert.Null(EntityComponentAdder.Add(doc, entity, factory, "TransformComponent"));
            Assert.Null(EntityComponentAdder.Add(doc, entity, factory, "CameraArmComponent"));
            Assert.True(EntityComponentAdder.CanAdd(entity, factory, "LightComponent"));
            Assert.Equal(new[] { "TransformComponent" }, entity.Components.Select(c => c.Type.Name));
        }

        [Fact]
        public void Add_AllowsSiblingTypes_SameBase()
        {
            (EntityDocument doc, Entity entity, EntityFactory factory) = NewDoc();
            EntityComponentAdder.Add(doc, entity, factory, "LightComponent");

            // 拒否は「同じ型」のみ(派生・基底の別型は追加できる)。
            ComponentInstance? point = EntityComponentAdder.Add(doc, entity, factory, "PointLightComponent");

            Assert.NotNull(point);
            Assert.Contains("PointLightComponent", entity.Components.Select(c => c.Type.Name));
        }

        [Fact]
        public void Add_UnknownType_ReturnsNull()
        {
            (EntityDocument doc, Entity entity, EntityFactory factory) = NewDoc();

            Assert.Null(EntityComponentAdder.Add(doc, entity, factory, "NoSuchComponent"));
            Assert.Empty(entity.Components);
        }

        [Fact]
        public void HasComponentOfType_ExactNameOnly()
        {
            (EntityDocument doc, Entity entity, EntityFactory factory) = NewDoc();
            EntityComponentAdder.Add(doc, entity, factory, "PointLightComponent");

            Assert.True(EntityComponentAdder.HasComponentOfType(entity, "PointLightComponent"));
            // 基底名では真にならない(候補の非表示は同一型のみ)。
            Assert.False(EntityComponentAdder.HasComponentOfType(entity, "LightComponent"));
        }
    }
}
