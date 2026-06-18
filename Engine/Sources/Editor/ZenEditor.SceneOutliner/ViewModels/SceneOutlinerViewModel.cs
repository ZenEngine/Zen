using System;
using System.Collections.Generic;
using System.Collections.ObjectModel;
using System.Linq;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Controls.Models.TreeDataGrid;
using Avalonia.Controls.Primitives;
using Avalonia.Controls.Selection;
using Avalonia.Controls.Templates;
using Avalonia.Data;
using Avalonia.Data.Converters;
using Avalonia.Input;
using Avalonia.Layout;
using CommunityToolkit.Mvvm.ComponentModel;
using ZenEditor.Core.Services;
using ZenEditor.Extensibility;
using ZenEditor.UI;

namespace ZenEditor.SceneOutliner.ViewModels
{
    public partial class SceneOutlinerViewModel : ObservableObject, IMenuContextProvider
    {
        private readonly ObservableCollection<AbstractSceneOutlinerTreeItem> _rootItems = new();
        public ObservableCollection<AbstractSceneOutlinerTreeItem> SelectedItems { get; } = new();

        /// <summary>TreeListView(TreeDataGrid)の列付き階層ソース。</summary>
        public HierarchicalTreeDataGridSource<AbstractSceneOutlinerTreeItem> Source { get; }

        private readonly IOutlinerDataSource _dataSource;

        /// <summary>検索フィルタ。一致するアイテムとその祖先のみ表示する。</summary>
        [ObservableProperty]
        private string _searchText = string.Empty;

        public SceneOutlinerViewModel(IOutlinerDataSource dataSource)
        {
            _dataSource = dataSource;

            SelectedItems.CollectionChanged += SelectedItems_CollectionChanged;

            Populate();

            Source = new HierarchicalTreeDataGridSource<AbstractSceneOutlinerTreeItem>(_rootItems)
            {
                Columns =
                {
                    // 一番左: 可視トグル(目アイコン)。View のみ・状態は ToggleButton 自身が保持する。
                    new TemplateColumn<AbstractSceneOutlinerTreeItem>(
                        null,
                        new FuncDataTemplate<AbstractSceneOutlinerTreeItem>(
                            (_, _) => new ToggleButton { Classes = { "eye" } }),
                        null,
                        new GridLength(26, GridUnitType.Pixel)),
                    // 「Name」列にエクスパンダ(展開トグル)を付ける。
                    // 表示は検索語ハイライト付き(HighlightTextBlock)。リネームは TreeDataGrid 標準の
                    // 編集ではなく、アイテムの IsEditing で TextBox と差し替える方式にして、
                    // クリック単体では編集に入らず F2 / 右クリック「Rename」だけで開始できるようにする。
                    // 検索語はグリッドの DataContext(この VM)の SearchText を祖先バインドで直接読む。
                    new HierarchicalExpanderColumn<AbstractSceneOutlinerTreeItem>(
                        new TemplateColumn<AbstractSceneOutlinerTreeItem>(
                            "Name",
                            new FuncDataTemplate<AbstractSceneOutlinerTreeItem>((_, _) => BuildNameCell()),
                            null,
                            null),
                        x => x.Children,
                        null,
                        x => x.IsExpanded),
                    new TextColumn<AbstractSceneOutlinerTreeItem, string>("Type", x => x.TypeLabel),
                },
            };

            if (Source.RowSelection is { } rowSelection)
            {
                rowSelection.SingleSelect = false;
                rowSelection.SelectionChanged += OnRowSelectionChanged;
            }
        }

        /// <summary>
        /// 「Name」セルを組み立てる。通常は <see cref="HighlightTextBlock"/>(検索語ハイライト付き)、
        /// アイテムが編集中(<c>IsEditing</c>)のときだけ <see cref="TextBox"/> を出す。
        /// 編集は F2 / 右クリック「Rename」からのみ開始される(クリック単体では入らない)。
        /// </summary>
        private static Control BuildNameCell()
        {
            var text = new HighlightTextBlock { VerticalAlignment = VerticalAlignment.Center };
            text.Bind(
                HighlightTextBlock.TextProperty,
                new Binding(nameof(AbstractSceneOutlinerTreeItem.DisplayName)));
            text.Bind(
                HighlightTextBlock.SearchTextProperty,
                new Binding("DataContext.SearchText")
                {
                    RelativeSource = new RelativeSource(RelativeSourceMode.FindAncestor)
                    {
                        AncestorType = typeof(TreeDataGrid),
                    },
                });
            text.Bind(
                Visual.IsVisibleProperty,
                new Binding(nameof(AbstractSceneOutlinerTreeItem.IsEditing)) { Converter = BoolConverters.Not });

            // 編集欄は再利用コントロール。フォーカス/Enter/Esc/外側クリックは中で処理される。
            var box = new InlineEditTextBox
            {
                Padding = new Thickness(2, 0),
                MinHeight = 0,
                VerticalAlignment = VerticalAlignment.Center,
                IsVisible = false,
            };
            box.Bind(
                TextBox.TextProperty,
                new Binding(nameof(AbstractSceneOutlinerTreeItem.EditingName)) { Mode = BindingMode.TwoWay });
            box.Bind(
                Visual.IsVisibleProperty,
                new Binding(nameof(AbstractSceneOutlinerTreeItem.IsEditing)));

            box.Committed += (_, _) => (box.DataContext as AbstractSceneOutlinerTreeItem)?.CommitRename();
            box.Cancelled += (_, _) => (box.DataContext as AbstractSceneOutlinerTreeItem)?.CancelRename();

            return new Panel { Children = { text, box } };
        }

        /// <summary>ルートが空かどうか（プレースホルダ表示の制御用）。</summary>
        public bool IsEmpty => _rootItems.Count == 0;

        partial void OnSearchTextChanged(string value) => Populate();

        public void Populate()
        {
            _rootItems.Clear();

            string filter = SearchText;
            bool hasFilter = !string.IsNullOrWhiteSpace(filter);

            foreach (OutlinerItem item in _dataSource.EnumerateItems())
            {
                AbstractSceneOutlinerTreeItem? node = hasFilter ? BuildFiltered(item, filter) : BuildNode(item);
                if (node != null)
                {
                    _rootItems.Add(node);
                }
            }

            OnPropertyChanged(nameof(IsEmpty));
        }

        private static AbstractSceneOutlinerTreeItem BuildNode(OutlinerItem item)
        {
            var node = new ActorTreeItem(item);
            foreach (OutlinerItem child in item.Children)
            {
                node.AddChild(BuildNode(child));
            }
            if (item.Children.Count > 0)
            {
                node.IsExpanded = true; // 既定で展開しておく
            }
            return node;
        }

        /// <summary>検索一致するアイテム＋その祖先だけからなる部分木を作る。一致無しなら null。</summary>
        private static AbstractSceneOutlinerTreeItem? BuildFiltered(OutlinerItem item, string filter)
        {
            bool selfMatch = item.Name.Contains(filter, StringComparison.OrdinalIgnoreCase);

            var matchedChildren = new List<AbstractSceneOutlinerTreeItem>();
            foreach (OutlinerItem child in item.Children)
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

            var node = new ActorTreeItem(item);
            foreach (AbstractSceneOutlinerTreeItem child in matchedChildren)
            {
                node.AddChild(child);
            }
            node.IsExpanded = true; // 一致を見せるため展開
            return node;
        }

        /// <summary>右クリックメニュー構築時に選択中アイテムを供給する。</summary>
        public IReadOnlyList<object> GetSelectedItems() => SelectedItems.Cast<object>().ToList();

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
                if (item is not ActorTreeItem dragItem)
                {
                    return false;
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

                OutlinerItem? newParentModel = (newParentNode as ActorTreeItem)?.Item;
                if (!_dataSource.CanReparent(dragItem.Item, newParentModel))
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
                if (item is not ActorTreeItem dragItem)
                {
                    continue;
                }

                OutlinerItem? newParentModel;
                int index;

                if (position == TreeDataGridRowDropPosition.Inside)
                {
                    newParentModel = (target as ActorTreeItem)?.Item;
                    index = newParentModel?.Children.Count ?? int.MaxValue;
                }
                else
                {
                    AbstractSceneOutlinerTreeItem? parentNode = target!.Parent;
                    newParentModel = (parentNode as ActorTreeItem)?.Item;
                    IList<AbstractSceneOutlinerTreeItem> siblings =
                        (IList<AbstractSceneOutlinerTreeItem>?)parentNode?.Children ?? _rootItems;
                    int targetIndex = siblings.IndexOf(target);
                    index = targetIndex + (position == TreeDataGridRowDropPosition.After ? 1 : 0);
                }

                _dataSource.Reparent(dragItem.Item, newParentModel, index);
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
        }

        private void SelectedItems_CollectionChanged(object? sender, System.Collections.Specialized.NotifyCollectionChangedEventArgs e)
        {
            _dataSource.SetSelectedItems(SelectedItems.OfType<ActorTreeItem>().Select(x => x.Item));
        }
    }
}
