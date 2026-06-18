using System;
using System.Collections.Generic;
using System.Linq;
using ZenEditor.ContentsBrowser.Services;

namespace ZenEditor.ContentsBrowser.Models
{
    public abstract class ContentBrowserDataProvider
    {
        private IContentBrowserItemDataSink? _dataSink;

        public abstract IEnumerable<ContentBrowserItem> EnumerateItemsAtPath(string path);

        virtual public IEnumerable<ContentBrowserItemData> EnumerateItemsMatchingFilter(ContentBrowserDataFilter filter)
        {
            return Enumerable.Empty<ContentBrowserItemData>();
        }

        public void QueueItemDataUpdate()
        {
            if (_dataSink is null)
            {
                throw new InvalidOperationException();
            }
            _dataSink?.QueueItemDataUpdate();
        }

        public void SetDataSink(IContentBrowserItemDataSink dataSink)
        {
            _dataSink = dataSink;
        }

        public abstract bool CreateFolder(string parentVirtualPath, string folderName, out string newVirtualPath);

        public abstract bool RenameFolder(string virtualPath, string newName, out string newVirtualPath);
    }
}
