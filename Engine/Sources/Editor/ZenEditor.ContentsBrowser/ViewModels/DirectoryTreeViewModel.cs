using CommunityToolkit.Mvvm.ComponentModel;
using System;
using System.Collections.Generic;
using System.Collections.ObjectModel;
using System.Linq;
using System.Text;
using ZenEditor.ContentsBrowser.Models;
using ZenEditor.ContentsBrowser.Services;
using ZenEditor.Core;
using ZenEditor.Core.Assets;
using ZenEditor.Extensibility;

namespace ZenEditor.ContentsBrowser.ViewModels
{
    public partial class DirectoryTreeViewModel : ObservableObject, IDisposable, IMenuContextProvider
    {
        private readonly ContentBrowserDataService _contentBrowserDataService;
        private readonly IAssetDatabase _assetDatabase;
        private readonly ObservableCollection<TreeItem> _treeRootItems = new();

        public event Action<string> SelectedPathChanged = delegate { };

        /// <summary>現在の(アンカー)選択。グリッドへの移動はこれを使う。</summary>
        [ObservableProperty]
        private TreeItem? _selectedItem;

        /// <summary>複数選択されたフォルダ群。コンテキストメニュー等の複数操作に使う。</summary>
        public ObservableCollection<TreeItem> SelectedItems { get; } = new();

        public DirectoryTreeViewModel(ContentBrowserDataService contentBrowserDataService, IAssetDatabase assetDatabase)
        {
            _assetDatabase = assetDatabase;
            _contentBrowserDataService = contentBrowserDataService;

            TreeRootItems = new ReadOnlyObservableCollection<TreeItem>(_treeRootItems);
            RefreshPathTree();

            _assetDatabase.OnFileLoaded += RefreshPathTree;
        }

        public ReadOnlyObservableCollection<TreeItem> TreeRootItems { get; }

        private bool _suppressSelectionEvent;

        /// <summary>右クリックメニュー構築時に選択中フォルダ群を供給する（複数選択対応）。</summary>
        public IReadOnlyList<object> GetSelectedItems()
        {
            if (SelectedItems.Count > 0)
            {
                return SelectedItems.Cast<object>().ToList();
            }
            return SelectedItem != null ? new object[] { SelectedItem } : Array.Empty<object>();
        }

        /// <summary>
        /// 指定仮想パスのツリーノードを選択・展開する（グリッド側を再更新させない silent 版）。
        /// 見つかれば true。
        /// </summary>
        public bool SelectPath(string virtualPath)
        {
            TreeItem? found = FindByPath(_treeRootItems, virtualPath, new List<TreeItem>());
            if (found == null)
            {
                return false;
            }

            _suppressSelectionEvent = true;
            SelectedItem = found;
            _suppressSelectionEvent = false;
            return true;
        }

        private static TreeItem? FindByPath(IEnumerable<TreeItem> items, string virtualPath, List<TreeItem> ancestors)
        {
            foreach (TreeItem item in items)
            {
                if (item.Item.GetPrimaryInternalItem()?.VirtualPath == virtualPath)
                {
                    foreach (TreeItem ancestor in ancestors)
                    {
                        ancestor.IsExpanded = true;
                    }
                    return item;
                }

                ancestors.Add(item);
                TreeItem? result = FindByPath(item.Children, virtualPath, ancestors);
                if (result != null)
                {
                    return result;
                }
                ancestors.RemoveAt(ancestors.Count - 1);
            }
            return null;
        }

        public void Dispose()
        {
            _assetDatabase.OnFileLoaded -= RefreshPathTree;
        }

        public void RefreshPathTree()
        {
            _treeRootItems.Clear();
            foreach (ContentBrowserItemData itemData in _contentBrowserDataService.EnumerateItemsMatchingFilter(
                new ContentBrowserDataFilter
                {
                    Path = "/",
                    Recursive = true,
                    ItemTypeFilter = ContentBrowserItemTypeFilter.IncludeFolders,
                }))
            {
                AddFolderItem(itemData);
            }
        }

        partial void OnSelectedItemChanged(TreeItem? value)
        {
            if (_suppressSelectionEvent)
            {
                return;
            }
            if (value?.Item.GetPrimaryInternalItem() is { } primary)
            {
                SelectedPathChanged.Invoke(primary.VirtualPath);
            }
        }

        public TreeItem? AddFolderItem(ContentBrowserItemData item)
        {
            if (!item.IsFolder())
            {
                return null;
            }
            string[] pathItemList = item.VirtualPath.Split('/', StringSplitOptions.RemoveEmptyEntries);

            TreeItem? parentTreeItem = null;
            IList<TreeItem> currentTreeItems = _treeRootItems;

            StringBuilder currentPathStr = new StringBuilder();
            currentPathStr.Append('/');

            for (int pathItemIndex = 0; pathItemIndex < pathItemList.Length; ++pathItemIndex)
            {
                bool isLeafmostItem = pathItemIndex == pathItemList.Length - 1;

                string folderName = pathItemList[pathItemIndex];
                PathHelper.Append(currentPathStr, folderName);

                TreeItem? currentTreeItem = null;
                foreach (TreeItem potentialTreeItem in currentTreeItems)
                {
                    if (potentialTreeItem.Item.GetDisplayName() == folderName)
                    {
                        currentTreeItem = potentialTreeItem;
                        break;
                    }
                }

                if (isLeafmostItem)
                {
                    if (currentTreeItem != null)
                    {
                        currentTreeItem.AppendItemData(item);
                    }
                    else
                    {
                        currentTreeItem = new TreeItem(item) { Parent = parentTreeItem };
                        currentTreeItems.Add(currentTreeItem);
                    }
                    return currentTreeItem;
                }

                if (currentTreeItem == null)
                {
                    currentTreeItem = new TreeItem(
                        new ContentBrowserItemData(ContentBrowserItemFlags.Type_Folder, folderName, currentPathStr.ToString()))
                    {
                        Parent = parentTreeItem,
                    };
                    currentTreeItems.Add(currentTreeItem);
                }

                parentTreeItem = currentTreeItem;
                currentTreeItems = parentTreeItem.Children;
            }

            return null;
        }
    }
}
