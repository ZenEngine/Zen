using System;
using System.Collections.Generic;
using System.Collections.ObjectModel;
using System.Linq;
using CommunityToolkit.Mvvm.ComponentModel;
using ZenEditor.Core.Assets;
using ZenEditor.UI;

namespace ZenEditor.ContentBrowser.ViewModels
{
    /// <summary>
    /// 左フォルダツリー。<see cref="ContentSourceRegistry"/> を単一の真実にし、ルート(実ルート + Favorites)を出す。
    /// 子は <see cref="TreeItem"/> が展開時に遅延ロードする(全再帰プリビルド・全再構築を廃止)。
    /// </summary>
    public sealed partial class DirectoryTreeViewModel : ObservableObject, IDisposable, ISelectionSource
    {
        private readonly ContentSourceRegistry _sources;
        private readonly IAssetTools _tools;
        private readonly ObservableCollection<TreeItem> _treeRootItems = new();
        private bool _suppressSelectionEvent;

        public event Action<string> SelectedPathChanged = delegate { };

        /// <summary>このツリーを所有する Content Browser ペイン(コマンドが親へ辿るため)。</summary>
        public ContentBrowserViewModel? Owner { get; internal set; }

        [ObservableProperty]
        public partial TreeItem? SelectedItem { get; set; }

        public ObservableCollection<TreeItem> SelectedItems { get; } = new();

        public DirectoryTreeViewModel(ContentSourceRegistry sources, IAssetTools tools)
        {
            _sources = sources;
            _tools = tools;
            TreeRootItems = new ReadOnlyObservableCollection<TreeItem>(_treeRootItems);
            RefreshPathTree();
            _sources.Changed += OnSourcesChanged;
        }

        /// <summary>選択フォルダのうち削除可能(実フォルダ・非ルート・非仮想)なものがあるか。</summary>
        public bool CanDeleteSelected => DeletableFolders().Any();

        /// <summary>選択中の実フォルダを(中身ごと)削除する。ルート・仮想は対象外。</summary>
        public int DeleteSelected()
        {
            int deleted = 0;
            foreach (TreeItem item in DeletableFolders().ToList())
            {
                if (_tools.DeleteFolder(item.Path))
                {
                    deleted++;
                }
            }
            return deleted; // 索引更新→Changed でツリーは自動リフレッシュ
        }

        /// <summary>ツリーに現れている実フォルダ(プレースホルダ除く)を全選択する(Ctrl+A)。</summary>
        public void SelectAll()
        {
            SelectedItems.Clear();
            var stack = new Stack<TreeItem>();
            foreach (TreeItem root in _treeRootItems)
            {
                stack.Push(root);
            }
            while (stack.Count > 0)
            {
                TreeItem node = stack.Pop();
                if (node.IsPlaceholder)
                {
                    continue;
                }
                if (node.Item.Kind == ContentItemKind.Folder)
                {
                    SelectedItems.Add(node);
                }
                foreach (TreeItem child in node.Children)
                {
                    stack.Push(child);
                }
            }
        }

        // 削除してよいツリー項目: 実フォルダ(仮想でない) かつ ルートでない(親がある)。
        private IEnumerable<TreeItem> DeletableFolders()
        {
            IEnumerable<TreeItem> selection = SelectedItems.Count > 0
                ? SelectedItems
                : SelectedItem != null ? new[] { SelectedItem } : Array.Empty<TreeItem>();
            return selection.Where(t => t.Parent != null && t.Item.Kind == ContentItemKind.Folder);
        }

        public ReadOnlyObservableCollection<TreeItem> TreeRootItems { get; }

        public IReadOnlyList<object> GetSelectedItems()
        {
            if (SelectedItems.Count > 0)
            {
                return SelectedItems.Cast<object>().ToList();
            }
            return SelectedItem != null ? new object[] { SelectedItem } : Array.Empty<object>();
        }

        /// <summary>ルートを作り直す(子は遅延)。ルートが少数なので軽い。</summary>
        public void RefreshPathTree()
        {
            _treeRootItems.Clear();
            foreach (ContentItem root in _sources.Roots)
            {
                _treeRootItems.Add(new TreeItem(root, _sources.GetFolders, _sources.HasChildren));
            }
        }

        // スキャン完了 / お気に入り変更 / 監視増分。展開済みノードだけ追従(遅延ロードはそのまま)。
        // 影響フォルダ(引数)はツリーでは使わない(展開済みノードの再取得は軽い)。
        private void OnSourcesChanged(string? affectedFolder)
        {
            foreach (TreeItem root in _treeRootItems)
            {
                root.Refresh();
            }
        }

        /// <summary>指定パスのノードを選択・展開する(グリッドを再更新させない silent 版)。見つかれば true。</summary>
        public bool SelectPath(string virtualPath)
        {
            TreeItem? found = FindAndExpand(virtualPath);
            if (found == null)
            {
                return false;
            }
            _suppressSelectionEvent = true;
            SelectedItem = found;
            _suppressSelectionEvent = false;
            return true;
        }

        private TreeItem? FindAndExpand(string path)
        {
            foreach (TreeItem root in _treeRootItems)
            {
                if (root.Path == path)
                {
                    return root;
                }
                if (IsUnder(path, root.Path))
                {
                    root.IsExpanded = true; // 展開で遅延ロード
                    if (DescendTo(root, path) is { } found)
                    {
                        return found;
                    }
                }
            }
            return null;
        }

        private static TreeItem? DescendTo(TreeItem node, string path)
        {
            node.EnsureLoaded();
            foreach (TreeItem child in node.Children)
            {
                if (child.Path == path)
                {
                    return child;
                }
                if (IsUnder(path, child.Path))
                {
                    child.IsExpanded = true;
                    if (DescendTo(child, path) is { } found)
                    {
                        return found;
                    }
                }
            }
            return null;
        }

        private static bool IsUnder(string path, string prefix) =>
            path == prefix || path.StartsWith(prefix + "/", StringComparison.Ordinal);

        partial void OnSelectedItemChanged(TreeItem? value)
        {
            if (!_suppressSelectionEvent && value != null)
            {
                SelectedPathChanged.Invoke(value.Path);
            }
        }

        public void Dispose()
        {
            _sources.Changed -= OnSourcesChanged;
        }
    }
}
