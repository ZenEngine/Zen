using System;
using System.Collections.Generic;
using System.Collections.ObjectModel;
using System.Linq;
using System.Threading.Tasks;
using CommunityToolkit.Mvvm.ComponentModel;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Entities;
using ZenEditor.PrefabEditor.ViewModels;

namespace ZenEditor.PrefabEditor.ViewModels
{
    /// <summary>
    /// Prefab 1 枚の編集セッション(Prefab Mode)。
    ///
    /// 編集は Core の <see cref="EntityDocument"/>(唯一の編集入口)を通す —— id 採番・索引・Undo・
    /// 変更通知はレベルと**同一の機構**。Prefab のためだけの編集経路は作らない。
    /// 窓は自分の <see cref="IUndoService"/> を持つ(本体シーンの履歴と混ざらない)。
    /// </summary>
    public sealed partial class PrefabEditorViewModel : ObservableObject
    {
        private readonly Prefab.PrefabAsset _asset;
        private readonly EntityFactory _entities;
        private readonly IAssetManager? _assets;

        public PrefabEditorViewModel(
            Prefab.PrefabAsset asset,
            EntityFactory entities,
            IUndoService undo,
            IAssetManager? assets = null)
        {
            _asset = asset;
            _entities = entities;
            _assets = assets;
            Undo = undo;

            // 永続 DTO → 実体モデル(+ 保存用スキーマの bind)。レベルと同じ経路。
            LevelPersistence.Hydrate(asset, entities);
            Document = new EntityDocument(asset, undo);
            Document.Changed += _ => RebuildTree();

            ComponentTypes = entities.ComponentTypeNames();
            RebuildTree();
            Selected = Nodes.FirstOrDefault();
        }

        public EntityDocument Document { get; }

        public IUndoService Undo { get; }

        public TypeRegistry Registry => _entities.Registry;

        /// <summary>追加できるコンポーネント型(スキーマ由来)。</summary>
        public IReadOnlyList<string> ComponentTypes { get; }

        public ObservableCollection<PrefabTreeNode> Nodes { get; } = new();

        [ObservableProperty]
        public partial PrefabTreeNode? Selected { get; set; }

        /// <summary>選択が変わった(ビューが詳細パネルを差し替える)。</summary>
        public event Action<PrefabTreeNode?>? SelectionChanged;

        partial void OnSelectedChanged(PrefabTreeNode? value) => SelectionChanged?.Invoke(value);

        /// <summary>選択エンティティの子として新しいエンティティを追加する(選択が無ければルート直下)。</summary>
        public void AddEntity()
        {
            EntityId parent = Selected?.Entity?.Id ?? EntityId.None;
            var entity = new Entity("Entity") { Id = Document.AllocateEntityId() };
            if (_entities.CreateDefaultComponent() is { } component)
            {
                component.Id = Document.AllocateComponentId();
                entity.AddComponent(component);
            }
            int index = parent.IsValid
                ? Document.Index.TryGetEntity(parent, out Entity p) ? p.Children.Count : 0
                : Document.Asset.Entities.Count;
            Document.ApplyLocalChange(new CreateEntity(entity, parent, index));
            SelectEntity(entity.Id);
        }

        /// <summary>選択エンティティへコンポーネントを追加する。</summary>
        public void AddComponent(string typeName)
        {
            if (Selected?.Entity is not { } owner || _entities.CreateComponent(typeName) is not { } component)
            {
                return;
            }
            // 1 エンティティ 1 型(ランタイムも wire も型名キーの upsert 前提)。同型は拒否する。
            if (owner.Components.Any(c => c.Type.Name == typeName))
            {
                return;
            }
            // schema の requires(C++ ZNCLASS(RequireComponent))を文書側でも解決する(レベルエディタと同じ)。
            foreach (ZnClass required in _entities.RequiredComponentClasses(component.Type))
            {
                bool satisfied = _entities.DerivesFrom(component.Type, required.Name)
                    || owner.Components.Any(c => _entities.DerivesFrom(c.Type, required.Name));
                if (satisfied || _entities.CreateComponent(required.Name) is not { } dependency)
                {
                    continue;
                }
                dependency.Id = Document.AllocateComponentId();
                Document.ApplyLocalChange(new AddComponentChange(owner.Id, dependency));
            }
            component.Id = Document.AllocateComponentId();
            Document.ApplyLocalChange(new AddComponentChange(owner.Id, component));
        }

        /// <summary>選択行を削除する(コンポーネント行ならコンポーネント、エンティティ行ならエンティティ)。</summary>
        public void DeleteSelected()
        {
            if (Selected is not { } selected || selected.Entity is not { } entity)
            {
                return;
            }
            if (selected.Component is { } component)
            {
                Document.ApplyLocalChange(new RemoveComponentChange(entity.Id, component));
                return;
            }
            // Prefab はルート 1 個が前提。ルートは消せない。
            if (Document.Asset.Entities.Contains(entity) && Document.Asset.Entities.Count == 1)
            {
                return;
            }
            Document.ApplyLocalChange(new DeleteEntity(entity.Id));
        }

        /// <summary>詳細パネルでの値編集(document を通らない)を未保存としてマークする。</summary>
        public void MarkDirty() => Document.MarkDirty();

        public Task SaveAsync() =>
            _assets != null && _asset.AssetId.IsValid ? _assets.SaveAsync(_asset) : Task.CompletedTask;

        private void RebuildTree()
        {
            // ツリーは行数が小さい(Prefab 1 枚)ので素直に作り直す。選択は id で復元する。
            EntityId selectedEntity = Selected?.Entity?.Id ?? EntityId.None;
            ComponentId selectedComponent = Selected?.Component?.Id ?? default;

            Nodes.Clear();
            foreach (Entity root in Document.Asset.Entities)
            {
                Nodes.Add(BuildNode(root));
            }

            Selected = FindNode(Nodes, selectedEntity, selectedComponent) ?? Nodes.FirstOrDefault();
        }

        private PrefabTreeNode BuildNode(Entity entity)
        {
            PrefabTreeNode node = PrefabTreeNode.ForEntity(entity);
            foreach (ComponentInstance component in entity.Components)
            {
                node.Children.Add(PrefabTreeNode.ForComponent(entity, component));
            }
            foreach (Entity child in entity.Children)
            {
                node.Children.Add(BuildNode(child));
            }
            return node;
        }

        private void SelectEntity(EntityId id) => Selected = FindNode(Nodes, id, default);

        private static PrefabTreeNode? FindNode(
            IEnumerable<PrefabTreeNode> nodes, EntityId entity, ComponentId component)
        {
            foreach (PrefabTreeNode node in nodes)
            {
                bool match = component.IsValid
                    ? node.Component?.Id == component
                    : !node.IsComponent && node.Entity?.Id == entity;
                if (match)
                {
                    return node;
                }
                if (FindNode(node.Children, entity, component) is { } found)
                {
                    return found;
                }
            }
            return null;
        }
    }
}
