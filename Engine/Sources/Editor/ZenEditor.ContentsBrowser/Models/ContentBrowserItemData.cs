using System;
using System.Linq;

namespace ZenEditor.ContentsBrowser.Models
{
    [Flags]
    public enum ContentBrowserItemFlags : byte
    {
        Type_Folder = 1 << 0,
        Type_File = 1 << 1,
        Type_MASK = Type_Folder | Type_File,
    }

    public sealed record ContentBrowserItemData : IEquatable<ContentBrowserItemData>
    {
        private readonly ContentBrowserItemFlags _contentBrowserItemType;

        public bool IsFolder() => _contentBrowserItemType.HasFlag(ContentBrowserItemFlags.Type_Folder);
        public bool IsFile() => _contentBrowserItemType.HasFlag(ContentBrowserItemFlags.Type_File);

        public string GetItemName() => _itemName;

        public string VirtualPath { get; }

        public ContentBrowserItemData(ContentBrowserItemFlags contentBrowserItemType, string itemName, string virtualPath)
        {
            _contentBrowserItemType = contentBrowserItemType;
            _itemName = itemName;
            VirtualPath = virtualPath;
        }


        private string _itemName;
    }
}
