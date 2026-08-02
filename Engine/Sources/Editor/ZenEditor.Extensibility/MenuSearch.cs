using System;
using System.Collections.Generic;

namespace ZenEditor.Extensibility
{
    /// <summary>メニュー内検索の一致 1 件。<see cref="Node"/> は元の葉ノード。</summary>
    public sealed class MenuSearchMatch
    {
        public required MenuNode Node { get; init; }

        /// <summary>親メニューの道筋(例: "Edit &gt; History")。ルート直下の項目は空文字。</summary>
        public required string Path { get; init; }
    }

    /// <summary>
    /// メニュー内検索の純ロジック(UI 非依存)。MenuNode 木 + クエリ → 平坦な一致リスト。
    /// 描画層(AvaloniaMenuFactory)がこれを使って検索欄の挿入/絞り込み表示を行う。
    /// </summary>
    public static class MenuSearch
    {
        /// <summary>総項目数がこれを超えるメニューにだけ検索欄を自動挿入する。</summary>
        public const int DefaultThreshold = 20;

        /// <summary>葉項目の総数(サブメニュー含む再帰。セパレータとサブメニュー見出し自体は数えない)。</summary>
        public static int CountItems(IReadOnlyList<MenuNode> nodes)
        {
            int count = 0;
            foreach (MenuNode n in nodes)
            {
                if (n.IsSeparator)
                {
                    continue;
                }
                count += n.Children.Count > 0 ? CountItems(n.Children) : 1;
            }
            return count;
        }

        /// <summary>このメニューに検索欄を出すべきか(総項目数 &gt; 閾値)。</summary>
        public static bool ShouldOfferSearch(IReadOnlyList<MenuNode> nodes, int threshold = DefaultThreshold) =>
            CountItems(nodes) > threshold;

        /// <summary>
        /// 全階層を flatten し、ラベルが部分一致(大文字小文字無視)する<b>実行可能な葉</b>だけを返す。
        /// クエリが空白のみなら空リスト(呼び手は通常の階層表示へ戻す)。
        /// </summary>
        public static IReadOnlyList<MenuSearchMatch> Filter(IReadOnlyList<MenuNode> nodes, string? query)
        {
            var result = new List<MenuSearchMatch>();
            if (string.IsNullOrWhiteSpace(query))
            {
                return result;
            }
            Collect(nodes, path: string.Empty, query.Trim(), result);
            return result;
        }

        private static void Collect(
            IReadOnlyList<MenuNode> nodes, string path, string query, List<MenuSearchMatch> result)
        {
            foreach (MenuNode n in nodes)
            {
                if (n.IsSeparator)
                {
                    continue;
                }
                if (n.Children.Count > 0)
                {
                    string childPath = path.Length == 0 ? n.Label : path + " > " + n.Label;
                    Collect(n.Children, childPath, query, result);
                    continue;
                }
                if (n.Command == null)
                {
                    continue; // 実行できない葉は平坦表示しても押せないので出さない。
                }
                if (n.Label.Contains(query, StringComparison.OrdinalIgnoreCase))
                {
                    result.Add(new MenuSearchMatch { Node = n, Path = path });
                }
            }
        }
    }
}
