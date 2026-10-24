using System.Collections.Generic;
using ZenEditor.Reflection.Entities;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// <see cref="EntityDocument"/> の O(1) 索引。EntityId/ComponentId → 実体 + 親子関係を引く。
    /// 3万 Entity 規模でも参照等価のツリー走査を避けて同定・同期できるようにする。
    /// 索引の維持は EntityDocument(の変更コマンド)が責任を持つ。
    /// </summary>
    public sealed class LevelIndex
    {
        public readonly record struct ComponentRef(EntityId Owner, ComponentInstance Component);

        private readonly Dictionary<EntityId, Entity> _entities = new();
        private readonly Dictionary<EntityId, EntityId> _parents = new(); // child → parent(未登録 = ルート)
        private readonly Dictionary<ComponentId, ComponentRef> _components = new();

        public int EntityCount => _entities.Count;

        /// <summary>索引にある全エンティティ(順序は不定)。走査中に構造を変えないこと。</summary>
        public IEnumerable<Entity> Entities => _entities.Values;
        public int ComponentCount => _components.Count;

        public bool TryGetEntity(EntityId id, out Entity entity) => _entities.TryGetValue(id, out entity!);
        public bool TryGetComponent(ComponentId id, out ComponentRef component) => _components.TryGetValue(id, out component);

        /// <summary>親(ルートなら <see cref="EntityId.None"/>)。</summary>
        public EntityId ParentOf(EntityId id) => _parents.TryGetValue(id, out EntityId parent) ? parent : EntityId.None;

        public void Clear()
        {
            _entities.Clear();
            _parents.Clear();
            _components.Clear();
        }

        /// <summary>アセット(レベル / Prefab)全体から索引を作り直す。派生エンティティも索引に入る。</summary>
        public void Rebuild(EntityAsset world)
        {
            Clear();
            foreach (Entity root in world.Entities)
            {
                AddSubtree(root, EntityId.None);
            }
        }

        /// <summary>entity とその子孫(+ コンポーネント)を索引へ登録する。</summary>
        public void AddSubtree(Entity entity, EntityId parent)
        {
            if (entity.Id.IsValid)
            {
                _entities[entity.Id] = entity;
                SetParent(entity.Id, parent);
            }
            foreach (ComponentInstance component in entity.Components)
            {
                if (component.Id.IsValid)
                {
                    _components[component.Id] = new ComponentRef(entity.Id, component);
                }
            }
            foreach (Entity child in entity.Children)
            {
                AddSubtree(child, entity.Id);
            }
        }

        /// <summary>entity とその子孫(+ コンポーネント)を索引から外す。</summary>
        public void RemoveSubtree(Entity entity)
        {
            foreach (ComponentInstance component in entity.Components)
            {
                _components.Remove(component.Id);
            }
            foreach (Entity child in entity.Children)
            {
                RemoveSubtree(child);
            }
            if (entity.Id.IsValid)
            {
                _entities.Remove(entity.Id);
                _parents.Remove(entity.Id);
            }
        }

        /// <summary>親リンクのみ更新する(reparent 用。子孫の登録は不変)。</summary>
        public void SetParent(EntityId id, EntityId parent)
        {
            if (parent.IsValid)
            {
                _parents[id] = parent;
            }
            else
            {
                _parents.Remove(id);
            }
        }

        public void AddComponent(EntityId owner, ComponentInstance component)
        {
            if (component.Id.IsValid)
            {
                _components[component.Id] = new ComponentRef(owner, component);
            }
        }

        public void RemoveComponent(ComponentId id) => _components.Remove(id);
    }
}
