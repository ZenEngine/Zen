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
        /// <summary>
        /// 描画時に線形→sRGB 符号化するか(既定 true)。false なら線形値をそのまま 8bit にして描く
        /// (ColorView の sRGB Preview OFF と同じ見せ方)。真値(Hue/Saturation/Value)には影響しない。
        /// </summary>
        public static readonly StyledProperty<bool> IsSrgbEncodedProperty =
            AvaloniaProperty.Register<HsvWheel, bool>(nameof(IsSrgbEncoded), true);

        private int _bitmapSize = -1;
        private bool _bitmapSrgb = true;
        private bool _dragging;

        // HSV は線形空間で回す(ColorView と同じ規約)ので、描画時に線形→sRGB 符号化する。
        // ピクセル毎の pow を避けるため 8bit 量子化した線形値→sRGB バイトの LUT を持つ。
        private static readonly byte[] LinearToSrgbLut = BuildLinearToSrgbLut();

        private static byte[] BuildLinearToSrgbLut()
        {
            var lut = new byte[256];
            for (int i = 0; i < 256; i++)
            {
                lut[i] = ColorMath.ToByte(ColorMath.LinearToSrgb(i / 255f));
            }
            return lut;
        }

        static HsvWheel()
        {
            AffectsRender<HsvWheel>(HueProperty, SaturationProperty, ValueProperty, IsSrgbEncodedProperty);
        }

        public double Hue { get => GetValue(HueProperty); set => SetValue(HueProperty, value); }
        public double Saturation { get => GetValue(SaturationProperty); set => SetValue(SaturationProperty, value); }
        public double Value { get => GetValue(ValueProperty); set => SetValue(ValueProperty, value); }
        public bool IsSrgbEncoded { get => GetValue(IsSrgbEncodedProperty); set => SetValue(IsSrgbEncodedProperty, value); }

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
            bool srgb = IsSrgbEncoded;
            // ホイールは常に V=1 で描く(Value は外部スライダの担当。ホイールまで暗くすると Hue/Sat が
            // 読めなくなる)。現在の Value はサムの塗りに反映する。
            if (_bitmap == null || _bitmapSize != px || _bitmapSrgb != srgb)
            {
                _bitmap = BuildWheel(px, 1.0, srgb);
                _bitmapSize = px;
                _bitmapSrgb = srgb;
            }

            double cx = b.Width / 2, cy = b.Height / 2, r = size / 2;
            context.DrawImage(_bitmap, new Rect(cx - r, cy - r, size, size));

            // サム(選択位置)。角度=Hue、半径=Saturation。
            double ang = Hue * Math.PI / 180.0;
            double rr = Math.Clamp(Saturation, 0, 1) * r;
            var tp = new Point(cx + Math.Cos(ang) * rr, cy - Math.Sin(ang) * rr);
            // サムは中空のリング(下のホイール=Hue/Sat がそのまま見える)。Value はホイールにもサムにも
            // 反映しない(V スライダとスウォッチの担当。中を実色で塗ると V を下げたとき黒く見えて紛らわしい)。
            context.DrawEllipse(null, new Pen(Brushes.Black, 3), tp, 6.5, 6.5);
            context.DrawEllipse(null, new Pen(Brushes.White, 1.5), tp, 6.5, 6.5);
        }

        private static unsafe WriteableBitmap BuildWheel(int size, double value, bool srgb)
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
                    // HSV→線形 RGB → 表示用に sRGB 符号化(カーソル下の色がスウォッチと一致する)。
                    (double r, double g, double bl) = ColorMath.HsvToRgb(hue, rad, value);
                    byte qb = ColorMath.ToByte(bl), qg = ColorMath.ToByte(g), qr = ColorMath.ToByte(r);
                    p[0] = srgb ? LinearToSrgbLut[qb] : qb; // B
                    p[1] = srgb ? LinearToSrgbLut[qg] : qg; // G
                    p[2] = srgb ? LinearToSrgbLut[qr] : qr; // R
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
