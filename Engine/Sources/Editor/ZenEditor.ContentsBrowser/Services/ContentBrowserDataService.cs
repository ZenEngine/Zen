
using System;
using System.Collections;
using System.Collections.Generic;
using ZenEditor.ContentsBrowser.Models;


namespace ZenEditor.ContentsBrowser.Services
{
    public delegate void ContentBrowserItemDataUpdated();

    public sealed class ContentBrowserDataService : IContentBrowserItemDataSink
    {
        private readonly ContentBrowserDataProvider _dataProvider;

        public event ContentBrowserItemDataUpdated ItemDataUpdated = delegate { };

        public ContentBrowserDataService(
            ContentBrowserDataProvider dataProvider)
        {
            _dataProvider = dataProvider;
            _dataProvider.SetDataSink(this);
        }

        public IEnumerable<ContentBrowserItemData> EnumerateItemsUnderPath(string path)
        {
            return EnumerateItemsMatchingFilter(new ContentBrowserDataFilter() { Path = path });
        }

        /// <summary>指定パス配下の全アイテム（フォルダ・ファイル）を再帰的に列挙する（検索用）。</summary>
        public IEnumerable<ContentBrowserItemData> EnumerateAllItemsUnderPath(string path)
        {
            return EnumerateItemsMatchingFilter(new ContentBrowserDataFilter() { Path = path, Recursive = true });
        }

        public IEnumerable<ContentBrowserItemData> EnumerateItemsMatchingFilter(ContentBrowserDataFilter filter)
        {
            return _dataProvider.EnumerateItemsMatchingFilter(filter);
        }

        public bool CreateFolder(string parentVirtualPath, string folderName, out string newVirtualPath)
        {
            return _dataProvider.CreateFolder(parentVirtualPath, folderName, out newVirtualPath);
        }

        public bool RenameFolder(string virtualPath, string newName, out string newVirtualPath)
        {
            return _dataProvider.RenameFolder(virtualPath, newName, out newVirtualPath);
        }

        public void QueueItemDataUpdate()
        {
            ItemDataUpdated.Invoke();
        }
    }
}
