using System;
using System.Collections.Generic;
using System.Collections.ObjectModel;
using System.Linq;
using CommunityToolkit.Mvvm.ComponentModel;
using ZenEditor.Core.Assets;
using ZenEditor.Extensibility;

namespace ZenEditor.ContentsBrowser.ViewModels
{
    /// <summary>
    /// 左フォルダツリー。<see cref="ContentSourceRegistry"/> を単一の真実にし、ルート(実ルート + Favorites)を出す。
    /// 子は <see cref="TreeItem"/> が展開時に遅延ロードする(全再帰プリビルド・全再構築を廃止)。
    /// </summary>
    public sealed partial class DirectoryTreeViewModel : ObservableObject, IDisposable, IMenuContextProvider
    {
        private readonly ContentSourceRegistry _sources;
        private readonly ObservableCollection<TreeItem> _treeRootItems = new();
        private bool _suppressSelectionEvent;

        public event Action<string> SelectedPathChanged = delegate { };

        [ObservableProperty]
        public partial TreeItem? SelectedItem { get; set; }

        public ObservableCollection<TreeItem> SelectedItems { get; } = new();

        public DirectoryTreeViewModel(ContentSourceRegistry sources)
        {
            _sources = sources;
            TreeRootItems = new ReadOnlyObservableCollection<TreeItem>(_treeRootItems);
            RefreshPathTree();
            _sources.Changed += OnSourcesChanged;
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
        private void OnSourcesChanged()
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
