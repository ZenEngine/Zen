using System;
using System.Collections.Generic;
using Avalonia;
using Avalonia.Controls;

namespace ZenEditor.ContentBrowser.Views
{
    /// <summary>
    /// パンくず用の横並びパネル。幅が足りないときはルート側(先頭)の子から順に隠し、末尾(現在フォルダ)は必ず残す。
    /// 先頭の子は「« オーバーフローボタン」として扱い、隠した子がある場合のみ表示する。
    /// 隠した数は <see cref="HiddenCount"/> に出す(ViewModel が « の一覧を作るのに使う)。
    /// </summary>
    public sealed class BreadcrumbPanel : Panel
    {
        public static readonly DirectProperty<BreadcrumbPanel, int> HiddenCountProperty =
            AvaloniaProperty.RegisterDirect<BreadcrumbPanel, int>(nameof(HiddenCount), o => o.HiddenCount);

        private int _hiddenCount;

        /// <summary>« に畳まれたセグメント数(オーバーフローボタン自身は含まない)。</summary>
        public int HiddenCount
        {
            get => _hiddenCount;
            private set => SetAndRaise(HiddenCountProperty, ref _hiddenCount, value);
        }

        /// <summary>
        /// 幅リスト(セグメント順)と使える幅から隠す個数を決める純関数。全部入るなら 0。入らないなら
        /// « の幅を差し引き、末尾から詰めて入る分を残す(末尾 1 個は幅に関わらず残す)。
        /// </summary>
        public static int ComputeHiddenCount(IReadOnlyList<double> widths, double available, double overflowWidth)
        {
            if (widths.Count == 0)
            {
                return 0;
            }
            double total = 0;
            foreach (double w in widths)
            {
                total += w;
            }
            if (total <= available)
            {
                return 0;
            }
            double remaining = available - overflowWidth;
            int visible = 0;
            for (int i = widths.Count - 1; i >= 0; i--)
            {
                if (visible > 0 && remaining - widths[i] < 0)
                {
                    break;
                }
                remaining -= widths[i];
                visible++;
            }
            return widths.Count - visible;
        }

        protected override Size MeasureOverride(Size availableSize)
        {
            double height = 0;
            double total = 0;
            foreach (Control child in Children)
            {
                child.Measure(new Size(double.PositiveInfinity, availableSize.Height));
                height = Math.Max(height, child.DesiredSize.Height);
                total += child.DesiredSize.Width;
            }
            return new Size(Math.Min(total, availableSize.Width), height);
        }

        protected override Size ArrangeOverride(Size finalSize)
        {
            if (Children.Count == 0)
            {
                HiddenCount = 0;
                return finalSize;
            }

            Control overflow = Children[0];
            var widths = new List<double>(Children.Count - 1);
            for (int i = 1; i < Children.Count; i++)
            {
                widths.Add(Children[i].DesiredSize.Width);
            }
            int hidden = ComputeHiddenCount(widths, finalSize.Width, overflow.DesiredSize.Width);

            // 隠す子は IsVisible を触らず 0 サイズで配置する(Arrange 中の IsVisible 変更は再レイアウトを誘発するため)。
            double x = 0;
            if (hidden > 0)
            {
                overflow.Arrange(new Rect(0, 0, overflow.DesiredSize.Width, finalSize.Height));
                x += overflow.DesiredSize.Width;
            }
            else
            {
                overflow.Arrange(new Rect(0, 0, 0, 0));
            }
            for (int i = 1; i < Children.Count; i++)
            {
                Control child = Children[i];
                if (i - 1 < hidden)
                {
                    child.Arrange(new Rect(0, 0, 0, 0));
                    continue;
                }
                // 末尾 1 個は残す約束なので、残り幅に収まらない場合は切り詰めて配置する(TextTrimming に任せる)。
                double w = Math.Max(0, Math.Min(child.DesiredSize.Width, finalSize.Width - x));
                child.Arrange(new Rect(x, 0, w, finalSize.Height));
                x += w;
            }
            HiddenCount = hidden;
            return finalSize;
        }
    }
}
