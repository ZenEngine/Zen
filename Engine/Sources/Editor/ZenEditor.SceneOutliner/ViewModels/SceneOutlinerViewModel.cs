using System;
using System.Collections.Generic;
using System.Collections.ObjectModel;
using System.Linq;
using Avalonia.Controls;
using Avalonia.Controls.Models.TreeDataGrid;
using Avalonia.Controls.Selection;
using Avalonia.Controls.Templates;
using Avalonia.Threading;
using CommunityToolkit.Mvvm.ComponentModel;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.Extensibility;
using ZenEditor.SceneOutliner.Views;

namespace ZenEditor.SceneOutliner.ViewModels
{
    public partial class SceneOutlinerViewModel : ObservableObject, ISelectionSource
    {
        private readonly ObservableCollection<AbstractSceneOutlinerTreeItem> _rootItems = new();
        public ObservableCollection<AbstractSceneOutlinerTreeItem> SelectedItems { get; } = new();

        /// <summary>
        /// TreeDataGrid の列付き階層ソース。View が <c>Source="{Binding Source}"</c> で結ぶ。
        /// セルの見た目とバインドは XAML(<see cref="Views.OutlinerItemCell"/>)側に置き、ここは
        /// 列構成(TreeDataGrid の制約上コードが必要)だけを宣言する。
        /// </summary>
        public HierarchicalTreeDataGridSource<AbstractSceneOutlinerTreeItem> Source { get; }

        private readonly IOutlinerDataSource _dataSource;
        private readonly ISelectionService? _selection;

        /// <summary>検索フィルタ。一致するアイテムとその祖先のみ表示する。</summary>
        [ObservableProperty]
        public partial string SearchText { get; set; } = string.Empty;

        public SceneOutlinerViewModel(IOutlinerDataSource dataSource, ISelectionService? selection = null)
        {
            _dataSource = dataSource;
            _selection = selection;
            if (_selection != null)
            {
                // モデル層の選択を購読し、外部(ランタイムのピッキング等)からの変更を行へ反映する。
                _selection.Changed += OnModelSelectionChanged;
            }
            // データ源の変化(シーン切替 = ISceneService 由来)で一覧を取り直す。
            _dataSource.Changed += () => Dispatcher.UIThread.Post(Populate);

            Populate();

            Source = new HierarchicalTreeDataGridSource<AbstractSceneOutlinerTreeItem>(_rootItems)
            {
                Columns =
                {
                    // 一番左: 可視トグル(目アイコン)。見た目・状態切替は XAML セル側で完結する。
                    new TemplateColumn<AbstractSceneOutlinerTreeItem>(
                        null,
                        new FuncDataTemplate<AbstractSceneOutlinerTreeItem>((_, _) => new OutlinerVisibilityCell()),
                        null,
                        new GridLength(26, GridUnitType.Pixel)),
                    // 「Name」列: エクスパンダ + XAML セル(表示/編集の切替・バインドは OutlinerItemCell 側)。
                    // 幅は Star(伸縮)。Auto だと内容幅で居座り、パネルを狭めたとき最後の Type 列を
                    // 右へ押し出して見えなくしてしまうため。比重を大きめ(3)にして Name を主に伸縮させる。
                    new HierarchicalExpanderColumn<AbstractSceneOutlinerTreeItem>(
                        new TemplateColumn<AbstractSceneOutlinerTreeItem>(
                            "Name",
                            new FuncDataTemplate<AbstractSceneOutlinerTreeItem>((_, _) => new OutlinerItemCell()),
                            null,
                            new GridLength(3, GridUnitType.Star)),
                        x => x.Children,
                        null,
                        x => x.IsExpanded),
                    // 最後の列。Star 幅でパネルの残り幅を埋めつつ、最小幅は確保する(潰れ防止)。
                    new TextColumn<AbstractSceneOutlinerTreeItem, string>(
                        "Type", x => x.TypeLabel, new GridLength(1, GridUnitType.Star),
                        new TextColumnOptions<AbstractSceneOutlinerTreeItem>
                        {
                            MinWidth = new GridLength(80, GridUnitType.Pixel),
                        }),
                },
            };

            if (Source.RowSelection is { } rowSelection)
            {
                rowSelection.SingleSelect = false;
                rowSelection.SelectionChanged += OnRowSelectionChanged;
            }
        }

        /// <summary>ルートが空かどうか（プレースホルダ表示の制御用）。</summary>
        public bool IsEmpty => _rootItems.Count == 0;

        partial void OnSearchTextChanged(string value) => Populate();

        public void Populate()
        {
            _rootItems.Clear();

            string filter = SearchText;
            bool hasFilter = !string.IsNullOrWhiteSpace(filter);

            // 最上位 = レベル(WorldAsset)。配下 = エンティティ(Entity ツリー)。
            WorldAsset? level = _dataSource.Level;
            if (level != null)
            {
                var levelNode = new LevelTreeItemViewModel(level);
                foreach (Entity entity in level.Entities)
                {
                    AbstractSceneOutlinerTreeItem? child =
                        hasFilter ? BuildFiltered(entity, filter) : BuildNode(entity);
                    if (child != null)
                    {
                        levelNode.AddChild(child);
                    }
                }
                // フィルタ時は一致が配下に無ければレベルごと隠す。無フィルタなら常に表示。
                if (!hasFilter || levelNode.Children.Count > 0)
                {
                    levelNode.IsExpanded = true;
                    _rootItems.Add(levelNode);
                }
            }

            OnPropertyChanged(nameof(IsEmpty));
        }

        private static AbstractSceneOutlinerTreeItem BuildNode(Entity entity)
        {
            var node = new EntityTreeItemViewModel(entity);
            foreach (Entity child in entity.Children)
            {
                node.AddChild(BuildNode(child));
            }
            if (entity.Children.Count > 0)
            {
                node.IsExpanded = true; // 既定で展開しておく
            }
            return node;
        }

        /// <summary>検索一致するエンティティ＋その祖先だけからなる部分木を作る。一致無しなら null。</summary>
        private static AbstractSceneOutlinerTreeItem? BuildFiltered(Entity entity, string filter)
        {
            bool selfMatch = entity.Name.Contains(filter, StringComparison.OrdinalIgnoreCase);

            var matchedChildren = new List<AbstractSceneOutlinerTreeItem>();
            foreach (Entity child in entity.Children)
            {
                AbstractSceneOutlinerTreeItem? filteredChild = BuildFiltered(child, filter);
                if (filteredChild != null)
                {
                    matchedChildren.Add(filteredChild);
                }
            }

            if (!selfMatch && matchedChildren.Count == 0)
            {
                return null;
            }

            var node = new EntityTreeItemViewModel(entity);
            foreach (AbstractSceneOutlinerTreeItem child in matchedChildren)
            {
                node.AddChild(child);
            }
            node.IsExpanded = true; // 一致を見せるため展開
            return node;
        }

        /// <summary>右クリックメニュー構築時に選択中アイテムを供給する。</summary>
        public IReadOnlyList<object> GetSelectedItems() => SelectedItems.Cast<object>().ToList();

        /// <summary>全ノードを選択する(Ctrl+A)。</summary>
        public void SelectAll()
        {
            if (Source.RowSelection is not { } rowSelection)
            {
                return;
            }
            // バッチで括らないと Select 1 回ごとに SelectionChanged → OnRowSelectionChanged が走り、
            // 毎回 SelectedItems を全件再構築して O(N^2)(= 全選択が激重)になる。End で 1 回に集約する。
            rowSelection.BeginBatchUpdate();
            try
            {
                foreach ((AbstractSceneOutlinerTreeItem _, IndexPath path) in EnumerateWithPath(_rootItems, default, true))
                {
                    rowSelection.Select(path);
                }
            }
            finally
            {
                rowSelection.EndBatchUpdate();
            }
        }

        /// <summary>単一選択時のみインラインリネームを開始できる。</summary>
        public bool CanRenameSelected => SelectedItems.Count == 1;

        /// <summary>
        /// 選択中の単一アイテムのインラインリネームを開始する。
        /// 右クリック「Rename」と F2 ショートカットの共通実体(どちらも Outliner.Rename コマンド経由)。
        /// </summary>
        public void BeginRenameSelected()
        {
            if (SelectedItems.Count == 1)
            {
                SelectedItems[0].BeginRename();
            }
        }

        // ===== ドラッグ&ドロップ（親子変更）。検証もコミットも Model 層経由。 =====

        /// <summary>dragged を target の位置(position)へ落としてよいか。UI 規則 + Model 検証。</summary>
        public bool CanDrop(
            IReadOnlyList<AbstractSceneOutlinerTreeItem> dragged,
            AbstractSceneOutlinerTreeItem? target,
            TreeDataGridRowDropPosition position)
        {
            if (target == null || position == TreeDataGridRowDropPosition.None || dragged.Count == 0)
            {
                return false;
            }

            foreach (AbstractSceneOutlinerTreeItem item in dragged)
            {
                if (item is not EntityTreeItemViewModel dragVm)
                {
                    return false; // エンティティ以外(レベル行)は移動対象外。
                }

                AbstractSceneOutlinerTreeItem? newParentNode =
                    position == TreeDataGridRowDropPosition.Inside ? target : target.Parent;

                // 自分自身・自分の子孫へは落とせない（循環防止）。
                if (newParentNode == item || IsDescendantOf(newParentNode, item))
                {
                    return false;
                }
                if (position == TreeDataGridRowDropPosition.Inside && target == item)
                {
                    return false;
                }

                // 親がレベル行(Entity 非保持)なら null=ルート扱い。
                Entity? newParentEntity = (newParentNode as EntityTreeItemViewModel)?.Entity;
                if (!_dataSource.CanReparent(dragVm.Entity, newParentEntity))
                {
                    return false;
                }
            }

            return true;
        }

        /// <summary>dragged を移動する。Model 層へコミットしてからツリーを作り直す。</summary>
        public void PerformDrop(
            IReadOnlyList<AbstractSceneOutlinerTreeItem> dragged,
            AbstractSceneOutlinerTreeItem? target,
            TreeDataGridRowDropPosition position)
        {
            if (!CanDrop(dragged, target, position))
            {
                return;
            }

            foreach (AbstractSceneOutlinerTreeItem item in dragged)
            {
                if (item is not EntityTreeItemViewModel dragVm)
                {
                    continue;
                }

                Entity? newParentEntity;
                int index;

                if (position == TreeDataGridRowDropPosition.Inside)
                {
                    newParentEntity = (target as EntityTreeItemViewModel)?.Entity;
                    index = newParentEntity?.Children.Count ?? int.MaxValue;
                }
                else
                {
                    AbstractSceneOutlinerTreeItem? parentNode = target!.Parent;
                    newParentEntity = (parentNode as EntityTreeItemViewModel)?.Entity;
                    IList<AbstractSceneOutlinerTreeItem> siblings =
                        (IList<AbstractSceneOutlinerTreeItem>?)parentNode?.Children ?? _rootItems;
                    int targetIndex = siblings.IndexOf(target);
                    index = targetIndex + (position == TreeDataGridRowDropPosition.After ? 1 : 0);
                }

                _dataSource.Reparent(dragVm.Entity, newParentEntity, index);
            }

            // Model が単一の真実。コミット後に再構築して表示を同期する。
            Populate();
        }

        private static bool IsDescendantOf(AbstractSceneOutlinerTreeItem? node, AbstractSceneOutlinerTreeItem ancestor)
        {
            for (AbstractSceneOutlinerTreeItem? n = node; n != null; n = n.Parent)
            {
                if (n == ancestor)
                {
                    return true;
                }
            }
            return false;
        }

        private void OnRowSelectionChanged(
            object? sender, TreeSelectionModelSelectionChangedEventArgs<AbstractSceneOutlinerTreeItem> e)
        {
            // SelectedItems を Clear+Add で作り直すと各ミューテーションで CollectionChanged が
            // 飛ぶため、ここでは publish せず、作り直し後に最終状態を 1 回だけ publish する
            // (中間の空状態が選択 Undo に積まれるのを防ぐ)。
            SelectedItems.Clear();
            if (Source.RowSelection is { } rowSelection)
            {
                foreach (AbstractSceneOutlinerTreeItem? item in rowSelection.SelectedItems)
                {
                    if (item != null)
                    {
                        SelectedItems.Add(item);
                    }
                }
            }
            PublishSelection();
        }

        private bool _applyingModelSelection;

        /// <summary>現在の選択を Model 層(データ源 + 選択サービス)へ 1 回だけ反映する。</summary>
        private void PublishSelection()
        {
            List<Entity> items = SelectedItems.OfType<EntityTreeItemViewModel>().Select(x => x.Entity).ToList();
            _dataSource.SetSelectedEntities(items);
            // モデル層へ選択を publish(source=this。自分が起こした変更は購読側で無視される)。
            if (!_applyingModelSelection)
            {
                _selection?.SetSelection(items.Where(e => e.Payload != null).Select(e => e.Payload!), source: this);
            }
        }

        /// <summary>モデル層の選択変更(外部要因)を TreeDataGrid の行選択へ反映する。</summary>
        private void OnModelSelectionChanged(object? source)
        {
            if (ReferenceEquals(source, this) || _selection == null)
            {
                return; // 自分が起こした変更は無視(ループ防止)。
            }
            if (Source.RowSelection is not { } rowSelection)
            {
                return;
            }

            var payloads = new HashSet<object>(_selection.Selection);
            _applyingModelSelection = true;
            rowSelection.BeginBatchUpdate(); // 多数選択時の SelectionChanged 連発(O(N^2))を 1 回に集約。
            try
            {
                rowSelection.Clear();
                foreach ((AbstractSceneOutlinerTreeItem node, IndexPath path) in EnumerateWithPath(_rootItems, default, true))
                {
                    if (node is EntityTreeItemViewModel e && e.Entity.Payload is { } payload && payloads.Contains(payload))
                    {
                        rowSelection.Select(path);
                    }
                }
            }
            finally
            {
                rowSelection.EndBatchUpdate();
                _applyingModelSelection = false;
            }
        }

        /// <summary>各ノードとその TreeDataGrid 上の IndexPath を列挙する。</summary>
        private static IEnumerable<(AbstractSceneOutlinerTreeItem node, IndexPath path)> EnumerateWithPath(
            IReadOnlyList<AbstractSceneOutlinerTreeItem> nodes, IndexPath prefix, bool isRoot)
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
}
