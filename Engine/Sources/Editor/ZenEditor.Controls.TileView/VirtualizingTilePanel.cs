// 本ファイルは Avalonia の VirtualizingStackPanel を参考に実装している。
// Avalonia is licensed under the MIT License, Copyright (c) AvaloniaUI OÜ.
using System;
using System.Collections.Generic;
using System.Collections.Specialized;
using System.Linq;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Controls.Generators;
using Avalonia.Input;
using Avalonia.Layout;
using Avalonia.VisualTree;

namespace ZenEditor.Controls
{
    /// <summary>
    /// 均一サイズのタイルを左→右に並べ、縦スクロールで折り返す<b>仮想化</b>パネル。
    /// 可視範囲のコンテナだけを実体化/リサイクルするため、数万件でもレンダリングコストは可視数に比例する。
    /// <see cref="ListBox"/> の <c>ItemsPanel</c> として使え、選択/コンテキストメニュー/ダブルクリックは
    /// ListBox 側がそのまま担う(本パネルはレイアウトと実体化だけ)。
    ///
    /// 実装は Avalonia の <c>VirtualizingStackPanel</c>(MIT, (c) AvaloniaUI OÜ)を参考にした均一タイル版。
    /// </summary>
    public class VirtualizingTilePanel : VirtualizingPanel
    {
        public static readonly StyledProperty<double> ItemWidthProperty =
            AvaloniaProperty.Register<VirtualizingTilePanel, double>(nameof(ItemWidth), 96d);

        public static readonly StyledProperty<double> ItemHeightProperty =
            AvaloniaProperty.Register<VirtualizingTilePanel, double>(nameof(ItemHeight), 110d);

        private readonly Dictionary<int, Realized> _realized = new();
        private readonly Dictionary<object, Stack<Control>> _recyclePool = new();
        private Rect _viewport;
        private int _columns = 1; // 直近の列数(ScrollIntoView / キーボード移動で使用)

        static VirtualizingTilePanel()
        {
            AffectsMeasure<VirtualizingTilePanel>(ItemWidthProperty, ItemHeightProperty);
        }

        /// <summary>1タイルの幅(均一)。</summary>
        public double ItemWidth
        {
            get => GetValue(ItemWidthProperty);
            set => SetValue(ItemWidthProperty, value);
        }

        /// <summary>1タイルの高さ(均一)。</summary>
        public double ItemHeight
        {
            get => GetValue(ItemHeightProperty);
            set => SetValue(ItemHeightProperty, value);
        }

        protected override void OnAttachedToVisualTree(VisualTreeAttachmentEventArgs e)
        {
            base.OnAttachedToVisualTree(e);
            EffectiveViewportChanged += OnEffectiveViewportChanged;
        }

        protected override void OnDetachedFromVisualTree(VisualTreeAttachmentEventArgs e)
        {
            base.OnDetachedFromVisualTree(e);
            EffectiveViewportChanged -= OnEffectiveViewportChanged;
        }

        private void OnEffectiveViewportChanged(object? sender, EffectiveViewportChangedEventArgs e)
        {
            _viewport = e.EffectiveViewport;
            InvalidateMeasure();
        }

        protected override Size MeasureOverride(Size availableSize)
        {
            ItemContainerGenerator? generator = ItemContainerGenerator;
            IReadOnlyList<object?> items = Items;
            int count = items.Count;
            if (generator is null || count == 0)
            {
                RecycleAll(generator);
                return default;
            }

            double itemW = Math.Max(1, ItemWidth);
            double itemH = Math.Max(1, ItemHeight);
            double availableWidth = double.IsInfinity(availableSize.Width) ? itemW : availableSize.Width;
            int columns = Math.Max(1, (int)(availableWidth / itemW));
            _columns = columns;
            int rows = (count + columns - 1) / columns;
            double extentHeight = rows * itemH;

            // 可視範囲(上下に1行ずつキャッシュ)を index 範囲へ変換。
            int firstRow;
            int lastRow;
            if (_viewport.Height <= 0)
            {
                firstRow = 0;
                lastRow = 0;
            }
            else
            {
                firstRow = Math.Max(0, (int)Math.Floor(_viewport.Top / itemH) - 1);
                lastRow = Math.Min(rows - 1, (int)Math.Floor((_viewport.Bottom - 1) / itemH) + 1);
            }
            int first = firstRow * columns;
            int last = Math.Min(count - 1, ((lastRow + 1) * columns) - 1);

            RealizeRange(generator, items, first, last);

            var measureSize = new Size(itemW, itemH);
            foreach (Realized r in _realized.Values)
            {
                r.Container.Measure(measureSize);
            }

            return new Size(columns * itemW, extentHeight);
        }

        protected override Size ArrangeOverride(Size finalSize)
        {
            double itemW = Math.Max(1, ItemWidth);
            double itemH = Math.Max(1, ItemHeight);
            int columns = Math.Max(1, (int)(finalSize.Width / itemW));
            _columns = columns;

            foreach (KeyValuePair<int, Realized> kv in _realized)
            {
                int row = kv.Key / columns;
                int col = kv.Key % columns;
                kv.Value.Container.Arrange(new Rect(col * itemW, row * itemH, itemW, itemH));
            }
            return finalSize;
        }

        private void RealizeRange(ItemContainerGenerator generator, IReadOnlyList<object?> items, int first, int last)
        {
            // 範囲外を recycle。
            List<int> outOfRange = _realized.Keys.Where(i => i < first || i > last).ToList();
            foreach (int i in outOfRange)
            {
                Realized r = _realized[i];
                _realized.Remove(i);
                generator.ClearItemContainer(r.Container);
                RemoveInternalChild(r.Container);
                if (r.RecycleKey is { } key)
                {
                    if (!_recyclePool.TryGetValue(key, out Stack<Control>? pool))
                    {
                        pool = new Stack<Control>();
                        _recyclePool[key] = pool;
                    }
                    pool.Push(r.Container);
                }
            }

            // 範囲内を realize。
            for (int index = first; index <= last; index++)
            {
                if (_realized.ContainsKey(index))
                {
                    continue;
                }
                object? item = items[index];
                Control container;
                if (!generator.NeedsContainer(item, index, out object? recycleKey))
                {
                    container = (Control)item!; // item 自身がコンテナ
                }
                else
                {
                    container = TakeRecycled(recycleKey) ?? generator.CreateContainer(item, index, recycleKey);
                }
                generator.PrepareItemContainer(container, item, index);
                AddInternalChild(container);
                generator.ItemContainerPrepared(container, item, index);
                _realized[index] = new Realized(container, recycleKey);
            }
        }

        private Control? TakeRecycled(object? recycleKey)
        {
            if (recycleKey is { } key && _recyclePool.TryGetValue(key, out Stack<Control>? pool) && pool.Count > 0)
            {
                return pool.Pop();
            }
            return null;
        }

        private void RecycleAll(ItemContainerGenerator? generator)
        {
            if (_realized.Count == 0)
            {
                return;
            }
            foreach (Realized r in _realized.Values)
            {
                generator?.ClearItemContainer(r.Container);
                RemoveInternalChild(r.Container);
            }
            _realized.Clear();
        }

        protected override void OnItemsChanged(IReadOnlyList<object?> items, NotifyCollectionChangedEventArgs e)
        {
            switch (e.Action)
            {
                case NotifyCollectionChangedAction.Add:
                    // 既存の realize 済みより後ろへの追加(末尾追加=検索/ナビのバッチ流入)なら index はずれない。
                    // 全 unrealize せず再 measure で新規可視分だけ realize する(Add 嵐でレイアウトを荒らさない)。
                    if (e.NewStartingIndex < 0 || _realized.Keys.Any(i => i >= e.NewStartingIndex))
                    {
                        RecycleAll(ItemContainerGenerator);
                    }
                    break;
                case NotifyCollectionChangedAction.Reset:
                    RecycleAll(ItemContainerGenerator);
                    _recyclePool.Clear();
                    break;
                default: // Remove / Replace / Move: index がずれるので作り直す。
                    RecycleAll(ItemContainerGenerator);
                    break;
            }
            InvalidateMeasure();
        }

        protected override void OnItemsControlChanged(ItemsControl? oldValue)
        {
            if (ItemsControl == null)
            {
                // 切り離し(ItemsPanel の差し替え等)。RemoveInternalChild は ItemsControl 必須で投げるので、
                // 旧 generator でコンテナを片付けてから子を直接空にする。
                foreach (Realized r in _realized.Values)
                {
                    oldValue?.ItemContainerGenerator.ClearItemContainer(r.Container);
                }
                _realized.Clear();
                Children.Clear();
            }
            else
            {
                RecycleAll(ItemContainerGenerator);
            }
            _recyclePool.Clear();
        }

        protected override Control? ScrollIntoView(int index)
        {
            int count = Items.Count;
            if (index < 0 || index >= count)
            {
                return null;
            }

            // 画面外でも、対象行が見えるよう ScrollViewer の縦オフセットを調整する。realize は viewport 変化で追従。
            ScrollViewer? scrollViewer = this.FindAncestorOfType<ScrollViewer>();
            if (scrollViewer is { } sv && sv.Viewport.Height > 0)
            {
                double itemH = Math.Max(1, ItemHeight);
                int row = index / Math.Max(1, _columns);
                double top = row * itemH;
                double bottom = top + itemH;
                double viewTop = sv.Offset.Y;
                double viewBottom = viewTop + sv.Viewport.Height;

                double newY = viewTop;
                if (top < viewTop)
                {
                    newY = top;
                }
                else if (bottom > viewBottom)
                {
                    newY = bottom - sv.Viewport.Height;
                }
                newY = Math.Max(0, newY);
                if (Math.Abs(newY - viewTop) > 0.5)
                {
                    sv.Offset = new Vector(sv.Offset.X, newY);
                }
            }

            return _realized.TryGetValue(index, out Realized r) ? r.Container : null;
        }

        protected override Control? ContainerFromIndex(int index) =>
            _realized.TryGetValue(index, out Realized r) ? r.Container : null;

        protected override int IndexFromContainer(Control container)
        {
            foreach (KeyValuePair<int, Realized> kv in _realized)
            {
                if (ReferenceEquals(kv.Value.Container, container))
                {
                    return kv.Key;
                }
            }
            return -1;
        }

        protected override IEnumerable<Control>? GetRealizedContainers() =>
            _realized.Values.Select(r => r.Container);

        protected override IInputElement? GetControl(NavigationDirection direction, IInputElement? from, bool wrap)
        {
            int count = Items.Count;
            if (count == 0)
            {
                return null;
            }

            int columns = Math.Max(1, _columns);
            int fromIndex = IndexOfContainerOf(from);
            int pageRows = Math.Max(1, _viewport.Height > 0 ? (int)(_viewport.Height / Math.Max(1, ItemHeight)) : 1);

            int target;
            switch (direction)
            {
                case NavigationDirection.Left:
                case NavigationDirection.Previous:
                    target = fromIndex < 0 ? 0 : fromIndex - 1;
                    break;
                case NavigationDirection.Right:
                case NavigationDirection.Next:
                    target = fromIndex < 0 ? 0 : fromIndex + 1;
                    break;
                case NavigationDirection.Up:
                    target = fromIndex < 0 ? 0 : fromIndex - columns;
                    break;
                case NavigationDirection.Down:
                    target = fromIndex < 0 ? 0 : fromIndex + columns;
                    break;
                case NavigationDirection.PageUp:
                    target = fromIndex < 0 ? 0 : fromIndex - (columns * pageRows);
                    break;
                case NavigationDirection.PageDown:
                    target = fromIndex < 0 ? 0 : fromIndex + (columns * pageRows);
                    break;
                case NavigationDirection.First:
                    target = 0;
                    break;
                case NavigationDirection.Last:
                    target = count - 1;
                    break;
                default:
                    return null;
            }

            target = Math.Clamp(target, 0, count - 1);
            ScrollIntoView(target); // 画面外なら可視化(直後は未 realize のこともある)
            return ContainerFromIndex(target);
        }

        // from(コンテナ自身、またはその子孫)が属する realize 済みコンテナの index を探す。
        private int IndexOfContainerOf(IInputElement? from)
        {
            Visual? current = from as Visual;
            while (current is not null)
            {
                foreach (KeyValuePair<int, Realized> kv in _realized)
                {
                    if (ReferenceEquals(kv.Value.Container, current))
                    {
                        return kv.Key;
                    }
                }
                current = current.GetVisualParent();
            }
            return -1;
        }

        private readonly record struct Realized(Control Container, object? RecycleKey);
    }
}
