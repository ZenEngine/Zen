

using System;
using System.Collections.Generic;
using System.IO;
using ZenEditor.Core;
using ZenEditor.Core.Assets;

namespace ZenEditor.ContentsBrowser.Models
{
    public class ContentBrowserAssetDataProvider : ContentBrowserDataProvider, IDisposable
    {
        private readonly IAssetDatabase _assetDatabase;

        public ContentBrowserAssetDataProvider(IAssetDatabase assetDatabase)
        {
            _assetDatabase = assetDatabase;
            _assetDatabase.AssetAdded += AssetDatabase_AssetAdded;
        }

        public override IEnumerable<ContentBrowserItemData> EnumerateItemsMatchingFilter(ContentBrowserDataFilter filter)
        {
            if (filter.ItemTypeFilter.HasFlag(ContentBrowserItemTypeFilter.IncludeFolders))
            {
                SearchOption option = filter.Recursive ? SearchOption.AllDirectories : SearchOption.TopDirectoryOnly;
                foreach (string subPath in _assetDatabase.EnumerateSubPaths(filter.Path, option))
                {
                    yield return CreateFolderItem(subPath);
                }
            }

            if (filter.ItemTypeFilter.HasFlag(ContentBrowserItemTypeFilter.IncludeFiles))
            {
                foreach (string filePath in _assetDatabase.EnumerateFiles(filter.Path))
                {
                    yield return CreateFileItem(filePath);
                }

                // 再帰検索時は配下フォルダのファイルも全て列挙する。
                if (filter.Recursive)
                {
                    foreach (string subPath in _assetDatabase.EnumerateSubPaths(filter.Path, SearchOption.AllDirectories))
                    {
                        foreach (string filePath in _assetDatabase.EnumerateFiles(subPath))
                        {
                            yield return CreateFileItem(filePath);
                        }
                    }
                }
            }
        }

        private void AssetDatabase_AssetAdded(AssetHandle asset)
        {
            QueueItemDataUpdate();
        }

        public void Dispose()
        {
            _assetDatabase.AssetAdded -= AssetDatabase_AssetAdded;
        }

        public override IEnumerable<ContentBrowserItem> EnumerateItemsAtPath(string path)
        {
            foreach (ContentBrowserItemData data in EnumerateItemsMatchingFilter(new ContentBrowserDataFilter { Path = path }))
            {
                yield return new ContentBrowserItem(data);
            }
        }

        public override bool CreateFolder(string parentVirtualPath, string folderName, out string newVirtualPath)
        {
            if (_assetDatabase.TryCreateFolder(parentVirtualPath, folderName, out newVirtualPath))
            {
                QueueItemDataUpdate();
                return true;
            }
            return false;
        }

        public override bool RenameFolder(string virtualPath, string newName, out string newVirtualPath)
        {
            if (_assetDatabase.TryRenameFolder(virtualPath, newName, out newVirtualPath))
            {
                QueueItemDataUpdate();
                return true;
            }
            return false;
        }

        private static ContentBrowserItemData CreateFolderItem(string folderVirtualPath)
        {
            return new ContentBrowserItemData(
                ContentBrowserItemFlags.Type_Folder,
                AssetPathHelper.GetShortName(folderVirtualPath),
                folderVirtualPath);
        }

        private static ContentBrowserItemData CreateFileItem(string fileVirtualPath)
        {
            return new ContentBrowserItemData(
                ContentBrowserItemFlags.Type_File,
                AssetPathHelper.GetShortName(fileVirtualPath),
                fileVirtualPath);
        }
    }
}
