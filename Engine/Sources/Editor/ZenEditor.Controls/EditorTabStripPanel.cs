using Avalonia;
using Avalonia.Controls;

namespace ZenEditor.Controls
{
    /// <summary>
    /// タブストリップ用のレイアウトパネル(Chrome 流)。タブは全て同じ幅で、
    /// 空きがあるうちは <see cref="MaxTabWidth"/>、増えると等分に縮み <see cref="MinTabWidth"/> で下限。
    /// </summary>
    public sealed class EditorTabStripPanel : Panel
    {
        public static readonly StyledProperty<double> MaxTabWidthProperty =
            AvaloniaProperty.Register<EditorTabStripPanel, double>(nameof(MaxTabWidth), 240.0);

        public static readonly StyledProperty<double> MinTabWidthProperty =
            AvaloniaProperty.Register<EditorTabStripPanel, double>(nameof(MinTabWidth), 96.0);

        public double MaxTabWidth
        {
            get => GetValue(MaxTabWidthProperty);
            set => SetValue(MaxTabWidthProperty, value);
        }

        public double MinTabWidth
        {
            get => GetValue(MinTabWidthProperty);
            set => SetValue(MinTabWidthProperty, value);
        }

        static EditorTabStripPanel()
        {
            AffectsMeasure<EditorTabStripPanel>(MaxTabWidthProperty, MinTabWidthProperty);
        }

        private double TabWidthFor(double available, int count)
        {
            if (count == 0)
            {
                return 0;
            }
            double width = double.IsInfinity(available) ? MaxTabWidth : available / count;
            return Math.Clamp(width, MinTabWidth, MaxTabWidth);
        }

        protected override Size MeasureOverride(Size availableSize)
        {
            double tabWidth = TabWidthFor(availableSize.Width, Children.Count);
            double height = 0;
            foreach (Control child in Children)
            {
                child.Measure(new Size(tabWidth, availableSize.Height));
                height = Math.Max(height, child.DesiredSize.Height);
            }
            double total = tabWidth * Children.Count;
            return new Size(double.IsInfinity(availableSize.Width) ? total : Math.Min(total, availableSize.Width), height);
        }

        protected override Size ArrangeOverride(Size finalSize)
        {
            double tabWidth = TabWidthFor(finalSize.Width, Children.Count);
            double x = 0;
            foreach (Control child in Children)
            {
                child.Arrange(new Rect(x, 0, tabWidth, finalSize.Height));
                x += tabWidth;
            }
            // スロット全幅を占有として返す(実寸を返すと Stretch 配置が中央寄せに落ちて
            // タブ列がストリップ中央へ寄ってしまう)。タブは常に左詰め。
            return finalSize;
        }
    }
}
