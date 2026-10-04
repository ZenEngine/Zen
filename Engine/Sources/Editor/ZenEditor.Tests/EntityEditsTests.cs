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
    /// <see cref="EntityEdits"/>(詳細パネル上部の Add Component の実体。レベル / Prefab 共通)の検証。
    /// requires(RequireComponent)の文書側解決と「1 エンティティ 1 型」の拒否が対象。
    /// </summary>
    public sealed class EntityEditsTests
    {
        private const string Json = """
        { "schemaVersion":1, "types":[
          { "name":"EntityComponent", "id":1, "category":"record", "fields":[] },
          { "name":"TransformComponent", "id":2, "category":"record", "super":"EntityComponent",
            "disallowMultiple":true, "fields":[] },
          { "name":"LightComponent", "id":3, "category":"record", "super":"EntityComponent",
            "requires":["TransformComponent"], "fields":[] },
          { "name":"PointLightComponent", "id":4, "category":"record", "super":"LightComponent", "fields":[] },
          { "name":"CameraArmComponent", "id":5, "category":"record", "super":"TransformComponent", "fields":[] },
          { "name":"AbstractShapeComponent", "id":6, "category":"record", "super":"EntityComponent", "constructible":false, "fields":[] },
          { "name":"PlainSettings", "id":7, "category":"record", "fields":[] }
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

            ComponentInstance? added = EntityEdits.AddComponent(doc, entity, factory, "LightComponent");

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
            EntityEdits.AddComponent(doc, entity, factory, "TransformComponent");

            EntityEdits.AddComponent(doc, entity, factory, "LightComponent");

            // Transform は既存で充足 → 二重追加しない。
            Assert.Equal(new[] { "TransformComponent", "LightComponent" },
                entity.Components.Select(c => c.Type.Name));
        }

        [Fact]
        public void Add_InheritsRequires_FromBaseChain()
        {
            (EntityDocument doc, Entity entity, EntityFactory factory) = NewDoc();

            // PointLight 自身は requires を宣言しないが、基底(Light)の requires(Transform)を継承する。
            EntityEdits.AddComponent(doc, entity, factory, "PointLightComponent");

            Assert.Equal(new[] { "TransformComponent", "PointLightComponent" },
                entity.Components.Select(c => c.Type.Name));
        }

        [Fact]
        public void Add_SkipsRequires_SatisfiedPolymorphically()
        {
            (EntityDocument doc, Entity entity, EntityFactory factory) = NewDoc();
            EntityEdits.AddComponent(doc, entity, factory, "CameraArmComponent");

            // CameraArm は Transform 派生 → Light の requires(Transform)は多相一致で充足済み。
            EntityEdits.AddComponent(doc, entity, factory, "LightComponent");

            Assert.Equal(new[] { "CameraArmComponent", "LightComponent" },
                entity.Components.Select(c => c.Type.Name));
        }

        [Fact]
        public void Add_AllowsTheSameTypeTwice_AsSeparateIndividuals()
        {
            (EntityDocument doc, Entity entity, EntityFactory factory) = NewDoc();
            ComponentInstance? first = EntityEdits.AddComponent(doc, entity, factory, "LightComponent");

            ComponentInstance? second = EntityEdits.AddComponent(doc, entity, factory, "LightComponent");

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
            Assert.NotNull(EntityEdits.AddComponent(doc, entity, factory, "TransformComponent"));

            // ZNCLASS(DisallowMultiple) を名乗る型は 1 個まで。派生(CameraArm は Transform の派生)も同じ枠に入る。
            Assert.False(EntityEdits.CanAddComponent(entity, factory, "TransformComponent"));
            Assert.False(EntityEdits.CanAddComponent(entity, factory, "CameraArmComponent"));
            Assert.Null(EntityEdits.AddComponent(doc, entity, factory, "TransformComponent"));
            Assert.Null(EntityEdits.AddComponent(doc, entity, factory, "CameraArmComponent"));
            Assert.True(EntityEdits.CanAddComponent(entity, factory, "LightComponent"));
            Assert.Equal(new[] { "TransformComponent" }, entity.Components.Select(c => c.Type.Name));
        }

        [Fact]
        public void Add_AllowsSiblingTypes_SameBase()
        {
            (EntityDocument doc, Entity entity, EntityFactory factory) = NewDoc();
            EntityEdits.AddComponent(doc, entity, factory, "LightComponent");

            // 拒否は「同じ型」のみ(派生・基底の別型は追加できる)。
            ComponentInstance? point = EntityEdits.AddComponent(doc, entity, factory, "PointLightComponent");

            Assert.NotNull(point);
            Assert.Contains("PointLightComponent", entity.Components.Select(c => c.Type.Name));
        }

        [Fact]
        public void Add_UnknownType_ReturnsNull()
        {
            (EntityDocument doc, Entity entity, EntityFactory factory) = NewDoc();

            Assert.Null(EntityEdits.AddComponent(doc, entity, factory, "NoSuchComponent"));
            Assert.Empty(entity.Components);
        }

        [Fact]
        public void HasComponentOfType_ExactNameOnly()
        {
            (EntityDocument doc, Entity entity, EntityFactory factory) = NewDoc();
            EntityEdits.AddComponent(doc, entity, factory, "PointLightComponent");

            Assert.True(EntityEdits.HasComponentOfType(entity, "PointLightComponent"));
            // 基底名では真にならない(候補の非表示は同一型のみ)。
            Assert.False(EntityEdits.HasComponentOfType(entity, "LightComponent"));
        }

        [Fact]
        public void Add_WithRequires_IsOneUndoStepAndOneChangedBatch()
        {
            (EntityDocument doc, Entity entity, EntityFactory factory) = NewDoc();
            int before = doc.Undo.AppliedCount;
            int batches = 0;
            doc.Changed += _ => batches++;

            EntityEdits.AddComponent(doc, entity, factory, "LightComponent"); // Transform(依存)+ Light

            // GUI の 1 回の Add Component = Undo 1 段・通知 1 回(以前は依存と主が別々に積まれて 2 段だった)。
            Assert.Equal(before + 1, doc.Undo.AppliedCount);
            Assert.Equal(1, batches);
            doc.Undo.Undo();
            Assert.Empty(entity.Components);
        }

        [Fact]
        public void PlanCreate_DefaultsToTransform_AndResolvesRequiresInOrder()
        {
            (EntityDocument doc, Entity root, EntityFactory factory) = NewDoc();

            EntityEdits.CreatePlan plain = EntityEdits.PlanCreate(doc, factory, "A", System.Array.Empty<string>(), EntityId.None);
            EntityEdits.CreatePlan light = EntityEdits.PlanCreate(doc, factory, "B", new[] { "LightComponent" }, root.Id);
            doc.ApplyLocalChanges(plain.Changes);
            doc.ApplyLocalChanges(light.Changes);

            Assert.Equal(new[] { "TransformComponent" }, plain.Entity!.Components.Select(c => c.Type.Name));
            Assert.Equal(new[] { "TransformComponent", "LightComponent" }, light.Entity!.Components.Select(c => c.Type.Name));
            Assert.Equal("LightComponent", light.Entity.TypeLabel); // 主役 = 最初に指定した型
            Assert.Same(light.Entity.Components[1], light.Entity.ActiveComponent);
            Assert.Equal(root.Id, doc.Index.ParentOf(light.Entity.Id));
            Assert.All(light.Entity.Components, c => Assert.True(doc.Index.TryGetComponent(c.Id, out _)));
        }

        [Fact]
        public void PlanCreate_RefusesUnknownTypes_DuplicatesAndMissingParents_WithoutTouchingTheDocument()
        {
            (EntityDocument doc, _, EntityFactory factory) = NewDoc();
            int entities = doc.Asset.Entities.Count;
            int applied = doc.Undo.AppliedCount;

            Assert.Contains("unknown component type", EntityEdits.PlanCreate(doc, factory, "X", new[] { "Nope" }, EntityId.None).Error);
            Assert.Contains("DisallowMultiple",
                EntityEdits.PlanCreate(doc, factory, "X", new[] { "TransformComponent", "CameraArmComponent" }, EntityId.None).Error);
            Assert.Contains("not found", EntityEdits.PlanCreate(doc, factory, "X", System.Array.Empty<string>(), new EntityId(999)).Error);
            Assert.Equal(entities, doc.Asset.Entities.Count);
            Assert.Equal(applied, doc.Undo.AppliedCount);
        }

        [Fact]
        public void PlanReparent_RefusesItselfAndDescendants()
        {
            (EntityDocument doc, Entity parent, EntityFactory factory) = NewDoc();
            EntityEdits.CreatePlan child = EntityEdits.PlanCreate(doc, factory, "Child", System.Array.Empty<string>(), parent.Id);
            doc.ApplyLocalChanges(child.Changes);
            EntityEdits.CreatePlan grandchild = EntityEdits.PlanCreate(doc, factory, "Grandchild", System.Array.Empty<string>(), child.Entity!.Id);
            doc.ApplyLocalChanges(grandchild.Changes);

            Assert.Contains("own parent", EntityEdits.PlanReparent(doc, parent.Id, parent.Id).Error);
            Assert.Contains("descendant", EntityEdits.PlanReparent(doc, parent.Id, grandchild.Entity!.Id).Error);
            Assert.NotNull(EntityEdits.ReparentProblem(doc, parent.Id, child.Entity.Id));

            EntityEdits.Plan toRoot = EntityEdits.PlanReparent(doc, grandchild.Entity.Id, EntityId.None);
            Assert.Null(toRoot.Error);
            doc.ApplyLocalChanges(toRoot.Changes);
            Assert.Equal(EntityId.None, doc.Index.ParentOf(grandchild.Entity.Id));
            Assert.Same(grandchild.Entity, doc.Asset.Entities[^1]); // 既定 = 末尾
        }

        [Fact]
        public void PlanCreate_AndPlanAdd_RefuseAbstractTypesAndNonComponents()
        {
            (EntityDocument doc, Entity entity, EntityFactory factory) = NewDoc();

            // 型名がスキーマにあっても、作れない(抽象)・EntityComponent の派生でない型は Add Component に出さない = 計画でも拒否する。
            foreach (string type in new[] { "AbstractShapeComponent", "PlainSettings", "EntityComponent" })
            {
                Assert.Contains("can be added", EntityEdits.PlanCreate(doc, factory, "X", new[] { type }, EntityId.None).Error);
                Assert.Contains("can be added", EntityEdits.PlanAddComponent(doc, entity, factory, type).Error);
            }
            Assert.Empty(entity.Components);
        }

        [Fact]
        public void PlanReparent_RefusesOutOfRangeIndex_AndNotMovingIsAnEmptyPlan()
        {
            (EntityDocument doc, Entity first, EntityFactory factory) = NewDoc();
            EntityEdits.CreatePlan second = EntityEdits.PlanCreate(doc, factory, "Second", System.Array.Empty<string>(), EntityId.None);
            doc.ApplyLocalChanges(second.Changes);
            int applied = doc.Undo.AppliedCount;

            // index は「自分を外した後の並び」= ルートに 2 個なら同じ親への移動は 0..1。
            Assert.Contains("out of range", EntityEdits.PlanReparent(doc, first.Id, EntityId.None, 2).Error);
            Assert.Contains("out of range", EntityEdits.PlanReparent(doc, first.Id, EntityId.None, -1).Error);
            Assert.Contains("out of range", EntityEdits.PlanReparent(doc, first.Id, second.Entity!.Id, 1).Error);

            EntityEdits.Plan stay = EntityEdits.PlanReparent(doc, first.Id, EntityId.None, 0);
            Assert.Null(stay.Error);
            Assert.Empty(stay.Changes);
            EntityEdits.Apply(doc, stay.Changes, "Reparent Entity");
            Assert.Equal(applied, doc.Undo.AppliedCount); // 動かないなら Undo も dirty も増えない

            EntityEdits.Plan toEnd = EntityEdits.PlanReparent(doc, first.Id, EntityId.None);
            Assert.Single(toEnd.Changes);
            doc.ApplyLocalChanges(toEnd.Changes);
            Assert.Equal(new[] { "Second", "E" }, doc.Asset.Entities.Select(e => e.Name));
        }

        [Fact]
        public void Apply_Delete_PrunesTheSelectionInTheSameUndoStep()
        {
            (EntityDocument doc, Entity parent, EntityFactory factory) = NewDoc();
            EntityEdits.CreatePlan child = EntityEdits.PlanCreate(doc, factory, "Child", System.Array.Empty<string>(), parent.Id);
            EntityEdits.CreatePlan other = EntityEdits.PlanCreate(doc, factory, "Other", System.Array.Empty<string>(), EntityId.None);
            doc.ApplyLocalChanges(child.Changes);
            doc.ApplyLocalChanges(other.Changes);
            var selection = new SelectionService(doc.Undo);
            selection.SetSelection(new object[] { child.Entity!, other.Entity! });
            int applied = doc.Undo.AppliedCount;

            // 親を消す = 選択中の子も消える。選択の解除と削除が同じ 1 段に入る(外からの操作の削除もアウトライナーと同じこれを通る)。
            EntityEdits.Apply(doc, doc.DeleteChangesFor(parent), "Delete Entity", selection);

            Assert.Equal(new object[] { other.Entity! }, selection.Selection);
            Assert.False(doc.Index.TryGetEntity(child.Entity.Id, out _));
            Assert.Equal(applied + 1, doc.Undo.AppliedCount);

            doc.Undo.Undo(); // 1 回で 個体の復元 → 再選択
            Assert.True(doc.Index.TryGetEntity(child.Entity.Id, out _));
            Assert.Equal(new object[] { child.Entity, other.Entity! }, selection.Selection);
        }

        [Fact]
        public void PlanRemoveComponent_RemovesOnlyComponentsOfThatEntity()
        {
            (EntityDocument doc, Entity entity, EntityFactory factory) = NewDoc();
            ComponentInstance light = EntityEdits.AddComponent(doc, entity, factory, "LightComponent")!;
            var stranger = factory.CreateComponent("LightComponent")!;

            Assert.NotNull(EntityEdits.PlanRemoveComponent(entity, stranger).Error);
            EntityEdits.Plan plan = EntityEdits.PlanRemoveComponent(entity, light);
            doc.ApplyLocalChanges(plan.Changes);

            Assert.Equal(new[] { "TransformComponent" }, entity.Components.Select(c => c.Type.Name));
            Assert.False(doc.Index.TryGetComponent(light.Id, out _));
        }
    }
}
