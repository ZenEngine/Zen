
using System.Collections.Generic;

namespace ZenEditor.ContentsBrowser.Models
{
    public class ContentBrowserItem
    {
        private readonly List<ContentBrowserItemData> _itemDataArray = new();

        public ContentBrowserItem(ContentBrowserItemData itemData)
        {
            _itemDataArray.Add(itemData);
        }

        public void Append(ContentBrowserItem other)
        {

        }

        public string GetDisplayName()
        {
            ContentBrowserItemData? primaryItemData = GetPrimaryInternalItem();
            return primaryItemData == null ? string.Empty : primaryItemData.GetItemName();
        }

        public bool CanDuplicate()
        {
            return false;
        }

        public bool CanDelete()
        {
            return false;
        }

        public bool Delete()
        {
            return false;
        }

        public bool CanRename()
        {
            return false;
        }

        public bool Rename(string newName)
        {
            return false;
        }

        public bool CanCopy()
        {
            return false;
        }

        public bool Copy(string destPath)
        {
            return false;
        }

        public bool CanMove()
        {
            return false;
        }

        public bool Move()
        {
            return false;
        }

        public ContentBrowserItemData? GetPrimaryInternalItem()
        {
            if (_itemDataArray.Count > 0)
            {
                return _itemDataArray[0];
            }
            return null;
        }

        public static implicit operator ContentBrowserItem(ContentBrowserItemData value)
        {
            return new ContentBrowserItem(value);
        }
    }
}
