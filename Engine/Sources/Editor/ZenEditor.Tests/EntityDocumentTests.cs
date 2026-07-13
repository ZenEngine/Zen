using System.Linq;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.Reflection.Entities;
using ZenEditor.Reflection.Mock;
using Xunit;

namespace ZenEditor.Tests
{
    public class EntityDocumentTests
    {
        private static (EntityDocument doc, UndoService undo) NewDoc()
        {
            var undo = new UndoService();
            var doc = new EntityDocument(new LevelAsset { Name = "L" }, undo);
            return (doc, undo);
        }

        private static EntityId Create(EntityDocument doc, EntityId parent, int index, string name)
        {
            EntityId id = doc.AllocateEntityId();
            doc.ApplyLocalChange(new CreateEntity(id, parent, index, name));
            return id;
        }

        [Fact]
        public void Create_RegistersInIndexAndTree()
        {
            (EntityDocument doc, _) = NewDoc();
            EntityId a = Create(doc, EntityId.None, 0, "A");

            Assert.True(doc.Index.TryGetEntity(a, out Entity entity));
            Assert.Equal("A", entity.Name);
            Assert.Same(entity, doc.Asset.Entities.Single());
            Assert.Equal(1, doc.Index.EntityCount);
        }

        [Fact]
        public void Create_Undo_Redo_KeepsSameId()
        {
            (EntityDocument doc, UndoService undo) = NewDoc();
            EntityId a = Create(doc, EntityId.None, 0, "A");

            undo.Undo();
            Assert.False(doc.Index.TryGetEntity(a, out _));
            Assert.Empty(doc.Asset.Entities);

            undo.Redo();
            Assert.True(doc.Index.TryGetEntity(a, out Entity restored));
            Assert.Equal(a, restored.Id); // 同一 id で復活
        }

        [Fact]
        public void Rename_Undo_RestoresName()
        {
            (EntityDocument doc, UndoService undo) = NewDoc();
            EntityId a = Create(doc, EntityId.None, 0, "A");

            doc.ApplyLocalChange(new RenameEntity(a, "Renamed"));
            Assert.Equal("Renamed", doc.GetEntity(a).Name);

            undo.Undo();
            Assert.Equal("A", doc.GetEntity(a).Name);
        }

        [Fact]
        public void Reparent_Undo_RestoresPosition()
        {
            (EntityDocument doc, UndoService undo) = NewDoc();
            EntityId a = Create(doc, EntityId.None, 0, "A");
            EntityId b = Create(doc, EntityId.None, 1, "B");

            doc.ApplyLocalChange(new ReparentEntity(b, a, 0));
            Assert.Equal(a, doc.Index.ParentOf(b));
            Assert.Single(doc.GetEntity(a).Children);
            Assert.Single(doc.Asset.Entities); // root だけ A

            undo.Undo();
            Assert.Equal(EntityId.None, doc.Index.ParentOf(b));
            Assert.Equal(2, doc.Asset.Entities.Count); // A, B が root に戻る
        }

        [Fact]
        public void Delete_RemovesSubtree_Undo_RestoresWithChildren()
        {
            (EntityDocument doc, UndoService undo) = NewDoc();
            EntityId parent = Create(doc, EntityId.None, 0, "P");
            EntityId child = Create(doc, parent, 0, "C");
            Assert.Equal(2, doc.Index.EntityCount);

            doc.ApplyLocalChange(new DeleteEntity(parent));
            Assert.False(doc.Index.TryGetEntity(parent, out _));
            Assert.False(doc.Index.TryGetEntity(child, out _)); // 子も索引から消える
            Assert.Equal(0, doc.Index.EntityCount);

            undo.Undo();
            Assert.True(doc.Index.TryGetEntity(parent, out _));
            Assert.True(doc.Index.TryGetEntity(child, out _)); // 子ごと復活
            Assert.Equal(2, doc.Index.EntityCount);
        }

        [Fact]
        public void Edit_MarksDirty_ClearResets()
        {
            (EntityDocument doc, _) = NewDoc();
            Assert.False(doc.IsDirty);

            bool last = false;
            doc.DirtyChanged += d => last = d;

            Create(doc, EntityId.None, 0, "A");
            Assert.True(doc.IsDirty);
            Assert.True(last);

            doc.ClearDirty();
            Assert.False(doc.IsDirty);
            Assert.False(last);
        }

        [Fact]
        public void AddComponent_Indexes_Undo_Removes()
        {
            (EntityDocument doc, UndoService undo) = NewDoc();
            EntityId e = Create(doc, EntityId.None, 0, "E");

            var factory = new EntityFactory(MockSchemaProvider.Build());
            ComponentInstance comp = factory.CreateDefaultComponent()!;
            comp.Id = doc.AllocateComponentId();

            doc.ApplyLocalChange(new AddComponentChange(e, comp));
            Assert.True(doc.Index.TryGetComponent(comp.Id, out LevelIndex.ComponentRef cref));
            Assert.Equal(e, cref.Owner);
            Assert.Contains(comp, doc.GetEntity(e).Components);
            Assert.True(doc.IsDirty);

            undo.Undo();
            Assert.False(doc.Index.TryGetComponent(comp.Id, out _)); // 索引から消える
            Assert.DoesNotContain(comp, doc.GetEntity(e).Components); // エンティティからも外れる
        }

        [Fact]
        public void Changed_FiresPerApply()
        {
            (EntityDocument doc, _) = NewDoc();
            int count = 0;
            doc.Changed += _ => count++;
            Create(doc, EntityId.None, 0, "A");
            Assert.Equal(1, count);
            Assert.Equal(1u, doc.Revision);
        }

        [Fact]
        public void Allocator_SeedsAboveExistingMaxId()
        {
            var undo = new UndoService();
            var world = new LevelAsset { Name = "L" };
            world.Entities.Add(new Entity("pre") { Id = new EntityId(5) });

            var doc = new EntityDocument(world, undo);

            Assert.Equal(new EntityId(6), doc.AllocateEntityId());
            Assert.True(doc.Index.TryGetEntity(new EntityId(5), out _)); // 既存 id も索引に
        }

        [Fact]
        public void Seed_AssignsIdsToEntitiesLackingThem()
        {
            var undo = new UndoService();
            var world = new LevelAsset { Name = "L" };
            world.Entities.Add(new Entity("noid")); // Id 未割当

            var doc = new EntityDocument(world, undo);

            Assert.True(world.Entities[0].Id.IsValid); // load 時に採番
            Assert.Equal(1, doc.Index.EntityCount);
        }
    }
}
