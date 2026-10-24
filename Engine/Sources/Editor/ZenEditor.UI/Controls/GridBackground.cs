using Avalonia;
using Avalonia.Controls;
using Avalonia.Media;

namespace ZenEditor.UI.Controls
{
    /// <summary>
    /// ノードグラフ背景のグリッド(MaterialEditor / ReferenceViewer 共用)。Nodify はグリッド描画を
    /// 内蔵しない(GridCellSize はスナップ用)ので自前で描く。
    /// エディタの <c>ViewportLocation</c>/<c>ViewportZoom</c> に追従してパン・ズームする。
    /// </summary>
    public sealed class GridBackground : Control
    {
        public static readonly StyledProperty<Point> ViewportLocationProperty =
            AvaloniaProperty.Register<GridBackground, Point>(nameof(ViewportLocation));

        public static readonly StyledProperty<double> ViewportZoomProperty =
            AvaloniaProperty.Register<GridBackground, double>(nameof(ViewportZoom), 1.0);

        public static readonly StyledProperty<double> CellSizeProperty =
            AvaloniaProperty.Register<GridBackground, double>(nameof(CellSize), 16.0);

        public static readonly StyledProperty<IBrush?> LineBrushProperty =
            AvaloniaProperty.Register<GridBackground, IBrush?>(nameof(LineBrush));

        public static readonly StyledProperty<IBrush?> MajorLineBrushProperty =
            AvaloniaProperty.Register<GridBackground, IBrush?>(nameof(MajorLineBrush));

        /// <summary>太線を引く間隔(セル数)。0 以下で無効。</summary>
        public static readonly StyledProperty<int> MajorEveryProperty =
            AvaloniaProperty.Register<GridBackground, int>(nameof(MajorEvery), 4);

        static GridBackground()
        {
            AffectsRender<GridBackground>(
                ViewportLocationProperty, ViewportZoomProperty, CellSizeProperty,
                LineBrushProperty, MajorLineBrushProperty, MajorEveryProperty, BoundsProperty);
        }

        public Point ViewportLocation
        {
            get => GetValue(ViewportLocationProperty);
            set => SetValue(ViewportLocationProperty, value);
        }

        public double ViewportZoom
        {
            get => GetValue(ViewportZoomProperty);
            set => SetValue(ViewportZoomProperty, value);
        }

        public double CellSize
        {
            get => GetValue(CellSizeProperty);
            set => SetValue(CellSizeProperty, value);
        }

        public IBrush? LineBrush
        {
            get => GetValue(LineBrushProperty);
            set => SetValue(LineBrushProperty, value);
        }

        public IBrush? MajorLineBrush
        {
            get => GetValue(MajorLineBrushProperty);
            set => SetValue(MajorLineBrushProperty, value);
        }

        public int MajorEvery
        {
            get => GetValue(MajorEveryProperty);
            set => SetValue(MajorEveryProperty, value);
        }

        public override void Render(DrawingContext context)
        {
            Rect bounds = Bounds;
            double zoom = ViewportZoom <= 0 ? 1.0 : ViewportZoom;
            double cell = CellSize * zoom;
            if (cell < 4 || bounds.Width <= 0 || bounds.Height <= 0)
            {
                return; // 細かすぎる/未レイアウトは描かない
            }

            var minor = new Pen(LineBrush ?? new SolidColorBrush(Color.FromArgb(40, 255, 255, 255)), 1);
            int major = MajorEvery;
            var majorPen = major > 1
                ? new Pen(MajorLineBrush ?? new SolidColorBrush(Color.FromArgb(70, 255, 255, 255)), 1)
                : minor;

            // スクリーン上の原点(グラフ座標 0)位置。グラフ点 g の画面位置 = (g - viewportLocation) * zoom。
            double originX = -ViewportLocation.X * zoom;
            double originY = -ViewportLocation.Y * zoom;

            // 最初の縦線のセル番号と画面 X。
            int firstCol = (int)System.Math.Floor((bounds.Left - originX) / cell);
            for (int col = firstCol; ; col++)
            {
                double x = originX + col * cell;
                if (x > bounds.Right) break;
                if (x < bounds.Left) continue;
                context.DrawLine(IsMajor(col, major) ? majorPen : minor,
                    new Point(x, bounds.Top), new Point(x, bounds.Bottom));
            }

            int firstRow = (int)System.Math.Floor((bounds.Top - originY) / cell);
            for (int row = firstRow; ; row++)
            {
                double y = originY + row * cell;
                if (y > bounds.Bottom) break;
                if (y < bounds.Top) continue;
                context.DrawLine(IsMajor(row, major) ? majorPen : minor,
                    new Point(bounds.Left, y), new Point(bounds.Right, y));
            }
        }

        private static bool IsMajor(int index, int every) => every > 1 && index % every == 0;
    }
}
