using CommunityToolkit.Mvvm.ComponentModel;
using System;
using System.Collections.ObjectModel;
using ZenEditor.ContentsBrowser.Models;

namespace ZenEditor.ContentsBrowser.ViewModels
{
    public sealed partial class TreeItem : ObservableObject
    {
        private TreeItem? _parent = null;


        private readonly ContentBrowserItem _item;

        [ObservableProperty]
        private bool _isExpanded = false;

        public TreeItem? Parent { get; set; } = null;

        public string NameText => _item.GetDisplayName();

        public ContentBrowserItem Item => _item;

        public TreeItem(ContentBrowserItem item)
        {
            _item = item;

        }

        public TreeItem(ContentBrowserItemData item)
        {
            if (!item.IsFolder())
            {
                throw new InvalidOperationException();
            }
            _item = item;
        }

        public ObservableCollection<TreeItem> Children { get; } = new();

        public void AppendItemData(ContentBrowserItemData item)
        {
            
        }

    }
}
