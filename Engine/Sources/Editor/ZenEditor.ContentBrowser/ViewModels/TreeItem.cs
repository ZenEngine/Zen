using System;
using System.Collections.Generic;
using System.Collections.ObjectModel;
using CommunityToolkit.Mvvm.ComponentModel;
using ZenEditor.Core.Assets;

namespace ZenEditor.ContentBrowser.ViewModels
{
    /// <summary>
    /// 左ツリーの1ノード。<see cref="ContentItem"/> を包み、子は**展開時に遅延ロード**する
    /// (全再帰プリビルドを廃止)。フォルダにはプレースホルダを置き、展開可能の見た目を出す。
    /// </summary>
    public sealed partial class TreeItem : ObservableObject
    {
        private readonly Func<string, IReadOnlyList<ContentItem>> _getFolders;
        private readonly Func<string, bool> _hasChildren;
        private readonly bool _isPlaceholder;
        private bool _loaded;

        public TreeItem(
            ContentItem item,
            Func<string, IReadOnlyList<ContentItem>> getFolders,
            Func<string, bool> hasChildren,
            TreeItem? parent = null)
            : this(item, getFolders, hasChildren, parent, isPlaceholder: false)
        {
        }

        private TreeItem(
            ContentItem item,
            Func<string, IReadOnlyList<ContentItem>> getFolders,
            Func<string, bool> hasChildren,
            TreeItem? parent,
            bool isPlaceholder)
        {
            Item = item;
            _getFolders = getFolders;
            _hasChildren = hasChildren;
            Parent = parent;
            _isPlaceholder = isPlaceholder;
            // 子フォルダがある折りたたみ可能ノードにだけプレースホルダを置く(空フォルダに展開矢印を出さない)。
            if (item.IsFolder && !isPlaceholder && hasChildren(item.Path))
            {
                Children.Add(MakePlaceholder());
            }
        }

        public ContentItem Item { get; }
        public string NameText => Item.DisplayName;
        public Avalonia.Media.IImage? Icon => IsPlaceholder ? null
            : Item.Kind == ContentItemKind.VirtualFolder ? ZenEditor.AssetTools.AssetTypeIcons.Favorites
            : IsExpanded ? ZenEditor.AssetTools.AssetTypeIcons.FolderOpen : ZenEditor.AssetTools.AssetTypeIcons.Folder;
        public string Path => Item.Path;
        public TreeItem? Parent { get; }

        /// <summary>展開可能を見せるためのダミー子ノード(実体なし)。全選択等の列挙からは除外する。</summary>
        public bool IsPlaceholder => _isPlaceholder;
        public ObservableCollection<TreeItem> Children { get; } = new();

        [ObservableProperty]
        [NotifyPropertyChangedFor(nameof(Icon))]
        public partial bool IsExpanded { get; set; }

        partial void OnIsExpandedChanged(bool value)
        {
            if (value)
            {
                EnsureLoaded();
            }
        }

        /// <summary>未ロードなら子を取得して展開する(SelectPath の経路ロードにも使う)。</summary>
        public void EnsureLoaded()
        {
            if (_loaded || _isPlaceholder)
            {
                return;
            }
            _loaded = true;
            Children.Clear();
            foreach (ContentItem c in _getFolders(Item.Path))
            {
                Children.Add(new TreeItem(c, _getFolders, _hasChildren, this));
            }
        }

        /// <summary>
        /// ソース変更時。未ロードなら子の有無を取り直して展開アイコン(プレースホルダ)を付け外しする
        /// (非同期スキャン完了後にルートへ展開矢印を出すため)。ロード済みなら子を取り直し、展開済みの子は追従。
        /// </summary>
        public void Refresh()
        {
            if (_isPlaceholder)
            {
                return;
            }
            if (!_loaded)
            {
                bool shouldHavePlaceholder = Item.IsFolder && _hasChildren(Item.Path);
                bool hasPlaceholder = Children.Count > 0;
                if (shouldHavePlaceholder && !hasPlaceholder)
                {
                    Children.Add(MakePlaceholder());
                }
                else if (!shouldHavePlaceholder && hasPlaceholder)
                {
                    Children.Clear();
                }
                return;
            }
            var expanded = new HashSet<string>();
            foreach (TreeItem c in Children)
            {
                if (c.IsExpanded)
                {
                    expanded.Add(c.Path);
                }
            }
            Children.Clear();
            foreach (ContentItem c in _getFolders(Item.Path))
            {
                var ti = new TreeItem(c, _getFolders, _hasChildren, this);
                if (expanded.Contains(c.Path))
                {
                    ti.IsExpanded = true; // 再帰ロード
                    ti.Refresh();
                }
                Children.Add(ti);
            }
        }

        private TreeItem MakePlaceholder() =>
            new(new ContentItem(string.Empty, "__placeholder__", ContentItemKind.Asset), _getFolders, _hasChildren, this, isPlaceholder: true);
    }
}
