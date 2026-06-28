using System.Collections.Generic;
using System.Collections.ObjectModel;
using System.Linq;
using Avalonia.Controls;
using Avalonia.Controls.Models.TreeDataGrid;
using Avalonia.Controls.Selection;
using Avalonia.Threading;
using CommunityToolkit.Mvvm.ComponentModel;
using CommunityToolkit.Mvvm.Input;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.Reflection.Entities;

namespace ZenEditor.App.ViewModels
{
    /// <summary>
    /// 選択中エンティティのコンポーネント階層を表示するパネル(UE の Components ツリー相当)。
    /// 選択(<see cref="ISelectionService"/>)に Entity が載ると、その Spatial コンポーネントをツリー、
    /// 非 Spatial をフラットなトップレベルとして表示する。ノードを選ぶと entity.ActiveComponent を更新し、
    /// 同じ Entity を再 publish して Details を切り替える(source=this でループ防止)。
    /// ドラッグ&ドロップで Spatial の親子を付け替えられる(Model 層 <see cref="Entity"/> が検証/コミット)。
    /// </summary>
    public partial class ComponentHierarchyViewModel : ObservableObject
    {
        private readonly ISelectionService _selection;
        private readonly EntityFactory _factory;
        private readonly ObservableCollection<ComponentNodeViewModel> _rootItems = new();
        private Entity? _entity;
        private bool _syncing;

        /// <summary>TreeDataGrid の列付き階層ソース。View が <c>Source="{Binding Source}"</c> で結ぶ。</summary>
        public HierarchicalTreeDataGridSource<ComponentNodeViewModel> Source { get; }

        /// <summary>「Add Component」で追加できる型(スキーマのコンポーネント型)。</summary>
        public ObservableCollection<string> AvailableComponentTypes { get; } = new();

        [ObservableProperty]
        public partial string? SelectedTypeToAdd { get; set; }

        [ObservableProperty]
        public partial string Title { get; set; } = "No selection";

        public ComponentHierarchyViewModel(ISelectionService selection, EntityFactory factory)
        {
            _selection = selection;
            _factory = factory;
            foreach (string name in factory.ComponentTypeNames())
            {
                AvailableComponentTypes.Add(name);
            }
            SelectedTypeToAdd = AvailableComponentTypes.Count > 0 ? AvailableComponentTypes[0] : null;

            Source = new HierarchicalTreeDataGridSource<ComponentNodeViewModel>(_rootItems)
            {
                Columns =
                {
                    new HierarchicalExpanderColumn<ComponentNodeViewModel>(
                        new TextColumn<ComponentNodeViewModel, string>(
                            "Name", x => x.Name, new GridLength(3, GridUnitType.Star)),
                        x => x.Children,
                        null,
                        x => x.IsExpanded),
                    new TextColumn<ComponentNodeViewModel, string>(
                        "Type", x => x.TypeLabel, new GridLength(1, GridUnitType.Star)),
                },
            };
            if (Source.RowSelection is { } rowSelection)
            {
                rowSelection.SingleSelect = true;
                rowSelection.SelectionChanged += OnRowSelectionChanged;
            }

            _selection.Changed += OnSelectionChanged;
            Sync();
        }

        /// <summary>
        /// 選択中エンティティへ <see cref="SelectedTypeToAdd"/> のコンポーネントを追加する。
        /// 追加先 Spatial の親は「現在選択中ノードが Spatial ならそれ、無ければルート」。
        /// </summary>
        [RelayCommand]
        private void AddComponent()
        {
            if (_entity is null || SelectedTypeToAdd is not { } typeName)
            {
                return;
            }
            if (_factory.CreateComponent(typeName) is not { } component)
            {
                return;
            }
            ComponentInstance? parentSpatial = SelectedNode?.Component is { IsSpatial: true } sel ? sel : null;
            _entity.AddComponent(component, parentSpatial);
            _entity.ActiveComponent = component;
            Sync(force: true);
        }

        private ComponentNodeViewModel? SelectedNode =>
            Source.RowSelection?.SelectedItem;

        private void OnSelectionChanged(object? source) => Dispatcher.UIThread.Post(() => Sync());

        private void Sync(bool force = false)
        {
            Entity? entity = _selection.Selection.OfType<Entity>().FirstOrDefault();
            if (!force && ReferenceEquals(entity, _entity))
            {
                return; // 同一エンティティ(自分起点の再 publish 含む)はツリーを作り直さない。
            }
            _entity = entity;

            _syncing = true;
            _rootItems.Clear();
            if (entity != null)
            {
                Title = entity.Name;
                // Spatial はルートから再帰、非 Spatial はトップレベルのフラット(UE の Components 欄相当)。
                if (entity.RootSpatial is { } root)
                {
                    _rootItems.Add(BuildNode(root));
                }
                foreach (ComponentInstance component in entity.Components)
                {
                    if (!component.IsSpatial)
                    {
                        _rootItems.Add(new ComponentNodeViewModel(component));
                    }
                }
                SelectNode(entity.ActiveComponent ?? entity.Components.FirstOrDefault());
            }
            else
            {
                Title = "No selection";
            }
            _syncing = false;
        }

        private static ComponentNodeViewModel BuildNode(ComponentInstance component)
        {
            var node = new ComponentNodeViewModel(component) { IsExpanded = component.Children.Count > 0 };
            foreach (ComponentInstance child in component.Children)
            {
                node.Children.Add(BuildNode(child));
            }
            return node;
        }

        private void SelectNode(ComponentInstance? target)
        {
            if (Source.RowSelection is not { } rowSelection)
            {
                return;
            }
            if (target is null)
            {
                rowSelection.Clear();
                return;
            }
            foreach ((ComponentNodeViewModel node, IndexPath path) in EnumerateWithPath(_rootItems, default, true))
            {
                if (ReferenceEquals(node.Component, target))
                {
                    rowSelection.SelectedIndex = path;
                    return;
                }
            }
        }

        private void OnRowSelectionChanged(
            object? sender, TreeSelectionModelSelectionChangedEventArgs<ComponentNodeViewModel> e)
        {
            if (_syncing || _entity is null || SelectedNode is not { } node)
            {
                return; // ツリー再構築中・選択無しはスキップ(ユーザー操作のときだけ反映)。
            }
            _entity.ActiveComponent = node.Component;
            // 同じ Entity を再 publish。Details が ActiveComponent を見て表示を切り替える。
            _selection.SetSelection(new object[] { _entity }, source: this);
        }

        // ===== ドラッグ&ドロップ(Spatial の親子付け替え)。検証もコミットも Model 層(Entity)経由。 =====

        /// <summary>dragged を target の位置へ落としてよいか。落とし先 Spatial を求めて Model 検証する。</summary>
        public bool CanDrop(
            IReadOnlyList<ComponentNodeViewModel> dragged,
            ComponentNodeViewModel? target,
            TreeDataGridRowDropPosition position)
        {
            if (_entity is null || target == null || position == TreeDataGridRowDropPosition.None || dragged.Count != 1)
            {
                return false;
            }
            ComponentInstance? newParent = ResolveDropParent(target, position);
            return _entity.CanReparentComponent(dragged[0].Component, newParent);
        }

        /// <summary>dragged を移動する。Model 層へコミットしてからツリーを作り直す。</summary>
        public void PerformDrop(
            IReadOnlyList<ComponentNodeViewModel> dragged,
            ComponentNodeViewModel? target,
            TreeDataGridRowDropPosition position)
        {
            if (_entity is null || !CanDrop(dragged, target, position) || target is null)
            {
                return;
            }
            ComponentInstance comp = dragged[0].Component;
            ComponentInstance? newParent = ResolveDropParent(target, position);
            if (newParent is null)
            {
                return;
            }

            int index;
            if (position == TreeDataGridRowDropPosition.Inside)
            {
                index = newParent.Children.Count;
            }
            else
            {
                int targetIndex = newParent.Children.IndexOf(target.Component);
                index = targetIndex + (position == TreeDataGridRowDropPosition.After ? 1 : 0);
            }

            _entity.ReparentComponent(comp, newParent, index);
            Sync(force: true); // Model が単一の真実。コミット後に再構築して同期する。
        }

        // Inside は target 自身が親、Before/After は target の親が落とし先(その子順で並べ替え)。
        private static ComponentInstance? ResolveDropParent(
            ComponentNodeViewModel target, TreeDataGridRowDropPosition position) =>
            position == TreeDataGridRowDropPosition.Inside ? target.Component : target.Component.Parent;

        private static IEnumerable<(ComponentNodeViewModel node, IndexPath path)> EnumerateWithPath(
            IReadOnlyList<ComponentNodeViewModel> nodes, IndexPath prefix, bool isRoot)
        {
            for (int i = 0; i < nodes.Count; i++)
            {
                IndexPath path = isRoot ? new IndexPath(i) : prefix.Append(i);
                yield return (nodes[i], path);
                foreach (var c in EnumerateWithPath(nodes[i].Children, path, false))
                {
                    yield return c;
                }
            }
        }
    }

    /// <summary>コンポーネント階層ツリーの 1 ノード。</summary>
    public sealed partial class ComponentNodeViewModel : ObservableObject
    {
        public ComponentInstance Component { get; }
        public string Name { get; }

        /// <summary>「Type」列。Spatial かどうかを示す(UE の Scene/非 Scene 区別相当)。</summary>
        public string TypeLabel { get; }

        [ObservableProperty]
        public partial bool IsExpanded { get; set; }

        public ObservableCollection<ComponentNodeViewModel> Children { get; } = new();

        public ComponentNodeViewModel(ComponentInstance component)
        {
            Component = component;
            Name = component.Name;
            TypeLabel = component.IsSpatial ? "Spatial" : "Component";
        }
    }
}
