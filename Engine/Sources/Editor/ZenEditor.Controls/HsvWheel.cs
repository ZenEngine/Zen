using System;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Data;
using Avalonia.Input;
using Avalonia.Media;
using Avalonia.Media.Imaging;
using Avalonia.Platform;

namespace ZenEditor.Controls
{
    /// <summary>
    /// 円形の HSV 選択(角度=Hue, 半径=Saturation, 明度=Value は外部スライダ)。
    /// 中身は WriteableBitmap でピクセル生成し、選択位置にサムを描く。
    /// </summary>
    public class HsvWheel : Control
    {
        public static readonly StyledProperty<double> HueProperty =
            AvaloniaProperty.Register<HsvWheel, double>(nameof(Hue), defaultBindingMode: BindingMode.TwoWay);

        public static readonly StyledProperty<double> SaturationProperty =
            AvaloniaProperty.Register<HsvWheel, double>(nameof(Saturation), defaultBindingMode: BindingMode.TwoWay);

        public static readonly StyledProperty<double> ValueProperty =
            AvaloniaProperty.Register<HsvWheel, double>(nameof(Value), 1.0, defaultBindingMode: BindingMode.TwoWay);

        private WriteableBitmap? _bitmap;
        private int _bitmapSize = -1;
        private double _bitmapValue = -1;
        private bool _dragging;

        static HsvWheel()
        {
            AffectsRender<HsvWheel>(HueProperty, SaturationProperty, ValueProperty);
        }

        public double Hue { get => GetValue(HueProperty); set => SetValue(HueProperty, value); }
        public double Saturation { get => GetValue(SaturationProperty); set => SetValue(SaturationProperty, value); }
        public double Value { get => GetValue(ValueProperty); set => SetValue(ValueProperty, value); }

        public override void Render(DrawingContext context)
        {
            Rect b = Bounds;
            double size = Math.Min(b.Width, b.Height);
            if (size < 4)
            {
                return;
            }
            // 物理ピクセルで生成する(論理サイズだと HiDPI で拡大されて縁が粗くなる)。
            double scaling = TopLevel.GetTopLevel(this)?.RenderScaling ?? 1.0;
            int px = Math.Max(4, (int)Math.Round(size * scaling));
            if (_bitmap == null || _bitmapSize != px || Math.Abs(_bitmapValue - Value) > 1e-4)
            {
                _bitmap = BuildWheel(px, Value);
                _bitmapSize = px;
                _bitmapValue = Value;
            }

            double cx = b.Width / 2, cy = b.Height / 2, r = size / 2;
            context.DrawImage(_bitmap, new Rect(cx - r, cy - r, size, size));

            // サム(選択位置)。角度=Hue、半径=Saturation。
            double ang = Hue * Math.PI / 180.0;
            double rr = Math.Clamp(Saturation, 0, 1) * r;
            var tp = new Point(cx + Math.Cos(ang) * rr, cy - Math.Sin(ang) * rr);
            context.DrawEllipse(null, new Pen(Brushes.Black, 3), tp, 6.5, 6.5);
            context.DrawEllipse(null, new Pen(Brushes.White, 1.5), tp, 6.5, 6.5);
        }

        private static unsafe WriteableBitmap BuildWheel(int size, double value)
        {
            var bmp = new WriteableBitmap(new PixelSize(size, size), new Vector(96, 96),
                PixelFormat.Bgra8888, AlphaFormat.Unpremul);
            using ILockedFramebuffer fb = bmp.Lock();
            byte* ptr = (byte*)fb.Address;
            int stride = fb.RowBytes;
            double c = size / 2.0;
            for (int y = 0; y < size; y++)
            {
                byte* row = ptr + y * stride;
                for (int x = 0; x < size; x++)
                {
                    byte* p = row + x * 4;
                    double dx = x + 0.5 - c, dy = c - (y + 0.5); // ピクセル中心でサンプル
                    double dist = Math.Sqrt(dx * dx + dy * dy);
                    // 縁は 1px 幅のフェザーで透過させる(2値切りだとジャギーになる)。
                    double alpha = Math.Clamp(c - dist + 0.5, 0.0, 1.0);
                    if (alpha <= 0.0)
                    {
                        p[0] = p[1] = p[2] = p[3] = 0; // 円の外は透明
                        continue;
                    }
                    double rad = Math.Min(dist / c, 1.0);
                    double hue = Math.Atan2(dy, dx) * 180.0 / Math.PI;
                    if (hue < 0) { hue += 360; }
                    (double r, double g, double bl) = ColorMath.HsvToRgb(hue, rad, value);
                    p[0] = ColorMath.ToByte(bl); // B
                    p[1] = ColorMath.ToByte(g);  // G
                    p[2] = ColorMath.ToByte(r);  // R
                    p[3] = (byte)Math.Round(alpha * 255.0); // A(縁のみ半透明)
                }
            }
            return bmp;
        }

        protected override void OnPointerPressed(PointerPressedEventArgs e)
        {
            _dragging = true;
            e.Pointer.Capture(this);
            SetFromPoint(e.GetPosition(this));
            e.Handled = true;
        }

        protected override void OnPointerMoved(PointerEventArgs e)
        {
            if (_dragging)
            {
                SetFromPoint(e.GetPosition(this));
            }
        }

        protected override void OnPointerReleased(PointerReleasedEventArgs e)
        {
            _dragging = false;
            e.Pointer.Capture(null);
        }

        private void SetFromPoint(Point p)
        {
            double size = Math.Min(Bounds.Width, Bounds.Height);
            double cx = Bounds.Width / 2, cy = Bounds.Height / 2, r = size / 2;
            double dx = p.X - cx, dy = cy - p.Y;
            double dist = Math.Sqrt(dx * dx + dy * dy);
            double hue = Math.Atan2(dy, dx) * 180.0 / Math.PI;
            if (hue < 0) { hue += 360; }
            Hue = hue;
            Saturation = r <= 0 ? 0 : Math.Clamp(dist / r, 0, 1);
        }
    }
}
