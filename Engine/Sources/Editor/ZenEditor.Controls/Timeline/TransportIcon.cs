using Avalonia;
using Avalonia.Controls;
using Avalonia.Controls.Documents;
using Avalonia.Media;

namespace ZenEditor.Controls.Timeline
{
    public enum TransportIconKind
    {
        GoToStart,
        StepBack,
        Play,
        Pause,
        StepForward,
        GoToEnd,
        Loop,
    }

    /// <summary>
    /// 再生操作のアイコン(ベクタ自前描画)。絵文字/記号グリフはフォントごとに形・色・メトリクスが変わり、
    /// カラー絵文字にフォールバックすると青い箱になる — そのため字ではなく図形で描く。
    /// 12×12 の設計格子を <see cref="Bounds"/> に収めて描き、色は <see cref="Foreground"/>(親から継承)。
    /// </summary>
    public class TransportIcon : Control
    {
        public static readonly StyledProperty<TransportIconKind> KindProperty =
            AvaloniaProperty.Register<TransportIcon, TransportIconKind>(nameof(Kind));

        public static readonly StyledProperty<IBrush?> ForegroundProperty =
            TextElement.ForegroundProperty.AddOwner<TransportIcon>();

        /// <summary>設計格子の大きさ(px)。既定 12。</summary>
        public static readonly StyledProperty<double> IconSizeProperty =
            AvaloniaProperty.Register<TransportIcon, double>(nameof(IconSize), 12);

        static TransportIcon()
        {
            AffectsRender<TransportIcon>(KindProperty, ForegroundProperty, IconSizeProperty);
            AffectsMeasure<TransportIcon>(IconSizeProperty);
        }

        public TransportIconKind Kind { get => GetValue(KindProperty); set => SetValue(KindProperty, value); }
        public IBrush? Foreground { get => GetValue(ForegroundProperty); set => SetValue(ForegroundProperty, value); }
        public double IconSize { get => GetValue(IconSizeProperty); set => SetValue(IconSizeProperty, value); }

        protected override Size MeasureOverride(Size availableSize) => new(IconSize, IconSize);

        public override void Render(DrawingContext context)
        {
            IBrush brush = Foreground ?? Brushes.White;
            double size = IconSize;
            double scale = size / 12.0;
            double ox = (Bounds.Width - size) / 2, oy = (Bounds.Height - size) / 2;
            using DrawingContext.PushedState t = context.PushTransform(Matrix.CreateScale(scale, scale) * Matrix.CreateTranslation(ox, oy));
            switch (Kind)
            {
                case TransportIconKind.Play:
                    Fill(context, brush, new Point(2.5, 1), new Point(11, 6), new Point(2.5, 11));
                    break;
                case TransportIconKind.Pause:
                    context.FillRectangle(brush, new Rect(2, 1.5, 3, 9), 0.5f);
                    context.FillRectangle(brush, new Rect(7, 1.5, 3, 9), 0.5f);
                    break;
                case TransportIconKind.StepForward:
                    context.FillRectangle(brush, new Rect(1, 1.5, 1.8, 9), 0.4f);
                    Fill(context, brush, new Point(4, 1.5), new Point(11, 6), new Point(4, 10.5));
                    break;
                case TransportIconKind.StepBack:
                    Fill(context, brush, new Point(8, 1.5), new Point(1, 6), new Point(8, 10.5));
                    context.FillRectangle(brush, new Rect(9.2, 1.5, 1.8, 9), 0.4f);
                    break;
                case TransportIconKind.GoToStart:
                    context.FillRectangle(brush, new Rect(1, 1.5, 1.8, 9), 0.4f);
                    Fill(context, brush, new Point(11, 1.5), new Point(3.5, 6), new Point(11, 10.5));
                    break;
                case TransportIconKind.GoToEnd:
                    Fill(context, brush, new Point(1, 1.5), new Point(8.5, 6), new Point(1, 10.5));
                    context.FillRectangle(brush, new Rect(9.2, 1.5, 1.8, 9), 0.4f);
                    break;
                case TransportIconKind.Loop:
                    DrawLoop(context, brush);
                    break;
            }
        }

        private static void Fill(DrawingContext context, IBrush brush, Point a, Point b, Point c)
        {
            var g = new StreamGeometry();
            using (StreamGeometryContext s = g.Open())
            {
                s.BeginFigure(a, true);
                s.LineTo(b);
                s.LineTo(c);
                s.EndFigure(true);
            }
            context.DrawGeometry(brush, null, g);
        }

        // 円弧(右上に切れ目)+ 矢じり。
        private static void DrawLoop(DrawingContext context, IBrush brush)
        {
            var pen = new Pen(brush, 1.6, lineCap: PenLineCap.Round);
            var arc = new StreamGeometry();
            using (StreamGeometryContext s = arc.Open())
            {
                // 中心 (6,6) 半径 4.2。開始 = 上(-70°)、終了 = 右(+20°)を空ける = 約 270° の弧。
                s.BeginFigure(new Point(6 + 4.2 * System.Math.Cos(-1.22), 6 + 4.2 * System.Math.Sin(-1.22)), false);
                s.ArcTo(new Point(6 + 4.2 * System.Math.Cos(0.35), 6 + 4.2 * System.Math.Sin(0.35)), new Size(4.2, 4.2), 0, true, SweepDirection.CounterClockwise);
                s.EndFigure(false);
            }
            context.DrawGeometry(null, pen, arc);
            // 矢じり(弧の始点で右向き)。
            Point tip = new(6 + 4.2 * System.Math.Cos(-1.22), 6 + 4.2 * System.Math.Sin(-1.22));
            Fill(context, brush, new Point(tip.X + 3.2, tip.Y + 0.2), new Point(tip.X - 0.4, tip.Y - 2.6), new Point(tip.X - 0.4, tip.Y + 3));
        }
    }
}
