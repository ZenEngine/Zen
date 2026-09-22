using System;
using System.Collections.Generic;
using System.Linq;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.UndoRedo;
using ZenEditor.Reflection.Entities;
using ZenEditor.Reflection.Mock;
using Xunit;

namespace ZenEditor.Tests
{
    public class EntityDocumentTests
    {
        private static (EntityDocument doc, UndoRedoHistory undo) NewDoc()
        {
            var undo = new UndoRedoHistory();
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
            (EntityDocument doc, UndoRedoHistory undo) = NewDoc();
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
            (EntityDocument doc, UndoRedoHistory undo) = NewDoc();
            EntityId a = Create(doc, EntityId.None, 0, "A");

            doc.ApplyLocalChange(new RenameEntity(a, "Renamed"));
            Assert.Equal("Renamed", doc.GetEntity(a).Name);

            undo.Undo();
            Assert.Equal("A", doc.GetEntity(a).Name);
        }

        [Fact]
        public void Reparent_Undo_RestoresPosition()
        {
            (EntityDocument doc, UndoRedoHistory undo) = NewDoc();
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
            (EntityDocument doc, UndoRedoHistory undo) = NewDoc();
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
        public void TopMost_DropsEntitiesWhoseAncestorIsAlsoListed()
        {
            (EntityDocument doc, _) = NewDoc();
            EntityId p = Create(doc, EntityId.None, 0, "P");
            EntityId c = Create(doc, p, 0, "C");
            EntityId gc = Create(doc, c, 0, "GC");
            EntityId other = Create(doc, EntityId.None, 1, "O");
            Entity E(EntityId id) => doc.Index.TryGetEntity(id, out Entity e) ? e : throw new Exception();

            // 親・子・孫と無関係な 1 個 → 親と無関係な 1 個だけ(順序は入力どおり)。
            List<Entity> top = doc.TopMost(new[] { E(gc), E(other), E(p), E(c) });
            Assert.Equal(new[] { other, p }, top.Select(e => e.Id).ToArray());
        }

        [Fact]
        public void DeleteMany_IsOneUndoEntry_RestoresAll()
        {
            (EntityDocument doc, UndoRedoHistory undo) = NewDoc();
            EntityId a = Create(doc, EntityId.None, 0, "A");
            EntityId b = Create(doc, EntityId.None, 1, "B");
            EntityId c = Create(doc, EntityId.None, 2, "C");

            // 複数選択の削除は「1 操作 = 1 Undo」。1 件ずつ積むと Ctrl+Z 1 回で 1 件しか戻らない。
            doc.ApplyLocalChanges(
                new ISceneChange[] { new DeleteEntity(a), new DeleteEntity(b), new DeleteEntity(c) },
                "Delete 3 Entities");
            Assert.Equal(0, doc.Index.EntityCount);

            undo.Undo();
            Assert.Equal(3, doc.Index.EntityCount);
            Assert.True(doc.Index.TryGetEntity(a, out _));
            Assert.True(doc.Index.TryGetEntity(b, out _));
            Assert.True(doc.Index.TryGetEntity(c, out _));

            // もう一度 Undo すると生成側が戻る = 削除ぶんの履歴は 3 件ではなく 1 件だった。
            undo.Undo();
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
            (EntityDocument doc, UndoRedoHistory undo) = NewDoc();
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
            var undo = new UndoRedoHistory();
            var world = new LevelAsset { Name = "L" };
            world.Entities.Add(new Entity("pre") { Id = new EntityId(5) });

            var doc = new EntityDocument(world, undo);

            Assert.Equal(new EntityId(6), doc.AllocateEntityId());
            Assert.True(doc.Index.TryGetEntity(new EntityId(5), out _)); // 既存 id も索引に
        }

        [Fact]
        public void Seed_AssignsIdsToEntitiesLackingThem()
        {
            var undo = new UndoRedoHistory();
            var world = new LevelAsset { Name = "L" };
            world.Entities.Add(new Entity("noid")); // Id 未割当

            var doc = new EntityDocument(world, undo);

            Assert.True(world.Entities[0].Id.IsValid); // load 時に採番
            Assert.Equal(1, doc.Index.EntityCount);
        }
    }
}
