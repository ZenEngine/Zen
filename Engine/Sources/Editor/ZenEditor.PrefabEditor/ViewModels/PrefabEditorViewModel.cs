using System;
using System.Collections.Generic;
using System.Collections.ObjectModel;
using System.Linq;
using System.Threading.Tasks;
using CommunityToolkit.Mvvm.ComponentModel;
using CommunityToolkit.Mvvm.Input;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.DetailPanel;
using ZenEditor.Extensibility;
using ZenEditor.DetailPanel.ViewModels;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Entities;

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
        private readonly AssetReferencePropertyEditor _assetEditor; // 必須(composition root が供給。野良 new 禁止)
        private readonly IClipboardService? _clipboard;

        public PrefabEditorViewModel(
            Prefab.PrefabAsset asset,
            EntityFactory entities,
            IUndoService undo,
            AssetReferencePropertyEditor assetEditor,
            IAssetManager? assets = null,
            IClipboardService? clipboard = null)
        {
            _asset = asset;
            _entities = entities;
            _assets = assets;
            _assetEditor = assetEditor;
            _clipboard = clipboard;
            Undo = undo;

            // 永続 DTO → 実体モデル(+ 保存用スキーマの bind)。レベルと同じ経路。
            LevelPersistence.Hydrate(asset, entities);
            Document = new EntityDocument(asset, undo);
            Document.Changed += _ => RebuildTree();

            ComponentTypes = entities.ComponentTypeNames();
            SelectedComponentType = ComponentTypes.FirstOrDefault(); // ComboBox の初期選択(View に持たせない)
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

        partial void OnSelectedChanged(PrefabTreeNode? value) => RebuildDetails();

        /// <summary>ComboBox で選択中の追加候補コンポーネント型(<see cref="AddSelectedComponentCommand"/> の対象)。</summary>
        [ObservableProperty]
        public partial string? SelectedComponentType { get; set; }

        /// <summary>
        /// 選択行の詳細パネル(コンポーネント行のみ非 null)。ビューは Content バインドで表示するだけ。
        /// 詳細編集は document を通らないので、値変更は <see cref="MarkDirty"/> で未保存マークだけ立てる
        /// (レベル側の ScenePropertyDirtyContribution と同じ役回り)。
        /// **遅延構築**: DetailPanelViewModel は内部で Avalonia コントロール(編集子)を組むため、
        /// ヘッドレスの VM 単体テストが選択変更でプラットフォーム初期化に触れないよう、読取時に構築する。
        /// </summary>
        public DetailPanelViewModel? Details
        {
            get
            {
                if (!_detailsBuilt)
                {
                    _detailsBuilt = true;
                    _details = BuildDetails(Selected);
                }
                return _details;
            }
        }

        private DetailPanelViewModel? _details;
        private bool _detailsBuilt;

        private void RebuildDetails()
        {
            _details = null;
            _detailsBuilt = false;
            OnPropertyChanged(nameof(Details));
        }

        private DetailPanelViewModel? BuildDetails(PrefabTreeNode? node)
        {
            if (node?.Component is not { } component)
            {
                return null;
            }

            // アセット参照ピッカーは DetailPanel の拡張点(RegisterEditor)から差す。基盤は AssetId を知らない。
            // ピッカーは ctor 必須引数(composition root の DI singleton)— ここでのフォールバック構築は
            // 「注入漏れで Show in Content Browser 等が静かに欠ける」事故になるので存在させない。
            var editors = new PropertyEditorRegistry();
            editors.RegisterEditor(_assetEditor.Create);

            var details = new DetailPanelViewModel(
                Undo,
                Registry,
                new SelectionService(), // 窓ローカル(本体の選択と混ざらない)
                _clipboard,
                editors: editors);
            details.SetObject(component.Type, component.Values);
            details.ValueChanged += MarkDirty;
            return details;
        }

        /// <summary>選択エンティティの子として新しいエンティティを追加する(選択が無ければルート直下)。</summary>
        [RelayCommand]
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

        /// <summary>ComboBox で選択中の型を選択エンティティへ追加する(ツールバーのボタン)。</summary>
        [RelayCommand]
        private void AddSelectedComponent()
        {
            if (SelectedComponentType is { } type)
            {
                AddComponent(type);
            }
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
        [RelayCommand]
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

        [RelayCommand]
        public Task SaveAsync() =>
            _assets != null && _asset.AssetId.IsValid ? _assets.SaveAsync(_asset) : Task.CompletedTask;

        // Ctrl+Z/Y(KeyBinding)。Undo プロパティと名前が衝突するため Edit 接尾辞。
        [RelayCommand]
        private void UndoEdit() => Undo.Undo();

        [RelayCommand]
        private void RedoEdit() => Undo.Redo();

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
