using System;
using System.Collections.Generic;

namespace ZenEditor.UI
{
    /// <summary>
    /// 階層パス付きの動的メニュー葉 1 件("Rendering/Light/Point Light" → Rendering ▸ Light ▸ Point Light)。
    /// <see cref="IMenuService.RegisterDynamicMenuTree"/> に渡すと、パスの各段がサブメニューとして展開される。
    /// </summary>
    public sealed class MenuTreeItem
    {
        /// <summary>"カテゴリ/…/表示名"。'/' 無しならルート直下。</summary>
        public required string Path { get; init; }

        public required Action<CommandContext> Execute { get; init; }

        /// <summary>メニュー項目 Id。null なら rootId + "/" + Path。</summary>
        public string? Id { get; init; }
    }

    /// <summary>
    /// パス付き葉の集合から、1 階層分の <see cref="MenuItemEntry"/> を作る純関数。
    /// サブメニュー項目の SubMenuId は <c>rootId/フォルダパス</c> で、<see cref="MenuService.Build"/> が
    /// その ID を同じ木の下の階層として再帰的に解決する。
    /// </summary>
    public static class MenuTree
    {
        /// <summary>
        /// <paramref name="folder"/>("" = ルート)直下の項目: サブフォルダ(名前順)→ その階層の葉(与えた順)。
        /// </summary>
        public static IReadOnlyList<MenuItemEntry> Entries(
            string rootId, string folder, IEnumerable<MenuTreeItem> items, string section)
        {
            string prefix = folder.Length == 0 ? "" : folder + "/";
            var subfolders = new SortedSet<string>(StringComparer.Ordinal);
            var leaves = new List<MenuTreeItem>();
            foreach (MenuTreeItem item in items)
            {
                int slash = item.Path.LastIndexOf('/');
                string dir = slash < 0 ? "" : item.Path[..slash];
                if (dir == folder)
                {
                    leaves.Add(item);
                }
                else if (dir.StartsWith(prefix, StringComparison.Ordinal))
                {
                    string rest = dir[prefix.Length..];
                    int next = rest.IndexOf('/');
                    subfolders.Add(next < 0 ? rest : rest[..next]);
                }
            }

            var entries = new List<MenuItemEntry>();
            int order = 0;
            foreach (string name in subfolders)
            {
                string id = rootId + "/" + prefix + name;
                entries.Add(new MenuItemEntry { Id = id, SubMenuId = id, Label = name, Section = section, Order = order++ });
            }
            foreach (MenuTreeItem leaf in leaves)
            {
                int slash = leaf.Path.LastIndexOf('/');
                entries.Add(new MenuItemEntry
                {
                    Id = leaf.Id ?? rootId + "/" + leaf.Path,
                    Label = slash < 0 ? leaf.Path : leaf.Path[(slash + 1)..],
                    Execute = leaf.Execute,
                    Section = section,
                    Order = order++,
                });
            }
            return entries;
        }
    }
}
