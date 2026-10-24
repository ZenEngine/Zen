using System;
using System.Collections.Generic;
using System.Linq;

namespace ZenEditor.Diagnostics.GpuMemory
{
    /// <summary>矩形(左上 + 幅・高さ)。描画の型(Avalonia)に依らない = 配置をテストから直接叩ける。</summary>
    public readonly record struct TreemapRect(double X, double Y, double Width, double Height)
    {
        public double Right => X + Width;
        public double Bottom => Y + Height;
        public double Area => Width * Height;
        public bool Contains(double x, double y) => x >= X && x < Right && y >= Y && y < Bottom;

        /// <summary>内側へ縮める(縮めきれなければ大きさ 0)。</summary>
        public TreemapRect Deflate(double left, double top, double right, double bottom) =>
            new(X + left, Y + top, Math.Max(0, Width - left - right), Math.Max(0, Height - top - bottom));
    }

    /// <summary>
    /// Squarified treemap(Bruls, Huizing, van Wijk 2000)。重みに比例した面積の矩形を、縦横比が 1 に近くなるように詰める。
    /// 入力の順に結果を返す(内部では大きい順に並べて詰める)。重み 0 以下は大きさ 0 の矩形。
    /// </summary>
    public static class TreemapLayout
    {
        public static IReadOnlyList<TreemapRect> Squarify(IReadOnlyList<double> weights, TreemapRect bounds)
        {
            var result = new TreemapRect[weights.Count];
            double total = weights.Where(w => w > 0).Sum();
            if (total <= 0 || bounds.Area <= 0)
            {
                for (int i = 0; i < result.Length; i++)
                {
                    result[i] = new TreemapRect(bounds.X, bounds.Y, 0, 0);
                }
                return result;
            }

            double scale = bounds.Area / total;
            List<(int Index, double Area)> items = weights
                .Select((w, i) => (Index: i, Area: Math.Max(0, w) * scale))
                .OrderByDescending(item => item.Area)
                .ToList();
            foreach ((int index, double area) in items.Where(item => item.Area <= 0))
            {
                result[index] = new TreemapRect(bounds.X, bounds.Y, 0, 0);
            }
            items.RemoveAll(item => item.Area <= 0);

            TreemapRect free = bounds;
            int start = 0;
            while (start < items.Count)
            {
                double side = Math.Min(free.Width, free.Height);
                int end = start + 1; // 行 = items[start, end)
                double rowArea = items[start].Area;
                double worst = Worst(items, start, end, rowArea, side);
                while (end < items.Count)
                {
                    double nextArea = rowArea + items[end].Area;
                    double nextWorst = Worst(items, start, end + 1, nextArea, side);
                    if (nextWorst > worst)
                    {
                        break; // 足すと縦横比が悪くなる = この行を確定
                    }
                    rowArea = nextArea;
                    worst = nextWorst;
                    end++;
                }
                free = PlaceRow(items, start, end, rowArea, free, result);
                start = end;
            }
            return result;
        }

        // 行の中で最も悪い縦横比(大きいほど細長い)。side = 行を並べる辺の長さ。
        private static double Worst(List<(int Index, double Area)> items, int start, int end, double rowArea, double side)
        {
            if (rowArea <= 0 || side <= 0)
            {
                return double.MaxValue;
            }
            double max = items[start].Area; // 大きい順なので先頭が最大
            double min = items[end - 1].Area;
            double side2 = side * side;
            double row2 = rowArea * rowArea;
            return Math.Max(side2 * max / row2, row2 / (side2 * min));
        }

        // 行を短い辺に沿って並べ、残りの矩形を返す。
        private static TreemapRect PlaceRow(List<(int Index, double Area)> items, int start, int end, double rowArea,
            TreemapRect free, TreemapRect[] result)
        {
            bool horizontalStrip = free.Width < free.Height; // 幅が短い = 上端に横帯を置く
            if (horizontalStrip)
            {
                double stripHeight = free.Width > 0 ? Math.Min(rowArea / free.Width, free.Height) : 0;
                double x = free.X;
                for (int i = start; i < end; i++)
                {
                    double w = stripHeight > 0 ? items[i].Area / stripHeight : 0;
                    if (i == end - 1)
                    {
                        w = free.Right - x; // 端数を最後で吸収(はみ出し・すき間を作らない)
                    }
                    result[items[i].Index] = new TreemapRect(x, free.Y, Math.Max(0, w), stripHeight);
                    x += w;
                }
                return new TreemapRect(free.X, free.Y + stripHeight, free.Width, Math.Max(0, free.Height - stripHeight));
            }
            else
            {
                double stripWidth = free.Height > 0 ? Math.Min(rowArea / free.Height, free.Width) : 0;
                double y = free.Y;
                for (int i = start; i < end; i++)
                {
                    double h = stripWidth > 0 ? items[i].Area / stripWidth : 0;
                    if (i == end - 1)
                    {
                        h = free.Bottom - y;
                    }
                    result[items[i].Index] = new TreemapRect(free.X, y, stripWidth, Math.Max(0, h));
                    y += h;
                }
                return new TreemapRect(free.X + stripWidth, free.Y, Math.Max(0, free.Width - stripWidth), free.Height);
            }
        }
    }

    /// <summary>配置済みの節 1 個(描画とヒットテストの単位)。Depth = 注目している節からの深さ(1 = 直下の子)。</summary>
    public readonly record struct TreemapItem(GpuMemoryNode Node, TreemapRect Rect, int Depth, bool HasLabelStrip);

    /// <summary>
    /// 注目している節の中を配置する(2 段まで入れ子)。子のある節は上端に見出しの帯を取り、その中へ子を詰める。
    /// 描画(TreemapView)とヒットテストが同じ配置を使う。
    /// </summary>
    public static class GpuMemoryTreemap
    {
        public const double HeaderHeight = 16;
        public const double Padding = 2;
        /// <summary>この大きさより小さい矩形には入れ子を作らない(読めないため)。</summary>
        public const double MinNestedSize = 48;

        public static IReadOnlyList<TreemapItem> Layout(GpuMemoryNode? focus, TreemapRect bounds, int maxDepth = 2)
        {
            var items = new List<TreemapItem>();
            if (focus != null)
            {
                LayoutChildren(focus, bounds, 1, maxDepth, items);
            }
            return items;
        }

        /// <summary>点の下にある最も深い節(無ければ null)。</summary>
        public static GpuMemoryNode? HitTest(IReadOnlyList<TreemapItem> items, double x, double y)
        {
            GpuMemoryNode? hit = null;
            int depth = 0;
            foreach (TreemapItem item in items)
            {
                if (item.Rect.Contains(x, y) && item.Depth > depth)
                {
                    hit = item.Node;
                    depth = item.Depth;
                }
            }
            return hit;
        }

        private static void LayoutChildren(GpuMemoryNode node, TreemapRect bounds, int depth, int maxDepth, List<TreemapItem> items)
        {
            IReadOnlyList<GpuMemoryNode> children = node.Children;
            if (children.Count == 0)
            {
                return;
            }
            IReadOnlyList<TreemapRect> rects = TreemapLayout.Squarify(children.Select(c => (double)c.Bytes).ToList(), bounds);
            for (int i = 0; i < children.Count; i++)
            {
                GpuMemoryNode child = children[i];
                TreemapRect rect = rects[i];
                if (rect.Width <= 0 || rect.Height <= 0)
                {
                    continue;
                }
                bool nest = depth < maxDepth && child.Children.Count > 0
                    && rect.Width >= MinNestedSize && rect.Height >= MinNestedSize;
                items.Add(new TreemapItem(child, rect, depth, nest));
                if (nest)
                {
                    TreemapRect inner = rect.Deflate(Padding, HeaderHeight, Padding, Padding);
                    LayoutChildren(child, inner, depth + 1, maxDepth, items);
                }
            }
        }
    }
}
