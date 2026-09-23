using System;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Media;
using ZenEditor.CurveEditor.Document;

namespace ZenEditor.CurveEditor.Views
{
    /// <summary>
    /// 色カーブ(R/G/B/A)の評価結果を時間軸に沿って塗る帯。x → tick は Document の TimeViewport と共有するので、
    /// 同じ幅の列に置いたルーラ/カーブビューと位置が揃う。表示は線形 → sRGB 変換、アルファは市松の上に合成。
    /// </summary>
    public sealed class CurveColorPreview : Control
    {
        public static readonly StyledProperty<CurveAssetDocument?> DocumentProperty =
            AvaloniaProperty.Register<CurveColorPreview, CurveAssetDocument?>(nameof(Document));

        private const double SampleStep = 2; // px
        private const double CheckerSize = 6;
        private static readonly IBrush CheckerLight = new SolidColorBrush(Color.FromRgb(0xCC, 0xCC, 0xCC));
        private static readonly IBrush CheckerDark = new SolidColorBrush(Color.FromRgb(0x88, 0x88, 0x88));

        private CurveAssetDocument? _subscribed;

        static CurveColorPreview()
        {
            AffectsRender<CurveColorPreview>(DocumentProperty);
            DocumentProperty.Changed.AddClassHandler<CurveColorPreview>((p, _) => p.Resubscribe());
        }

        public CurveAssetDocument? Document { get => GetValue(DocumentProperty); set => SetValue(DocumentProperty, value); }

        private void Resubscribe()
        {
            if (_subscribed != null)
            {
                _subscribed.Time.Changed -= InvalidateVisual;
                _subscribed.Curves.Invalidated -= InvalidateVisual;
            }
            _subscribed = Document;
            if (_subscribed != null)
            {
                _subscribed.Time.Changed += InvalidateVisual;
                _subscribed.Curves.Invalidated += InvalidateVisual;
            }
        }

        /// <summary>秒位置の表示色(線形 RGBA → sRGB 8bit。範囲外はクランプ)。テストからも使う。</summary>
        public static Color DisplayColorAt(CurveAssetDocument doc, double seconds)
        {
            float r = doc.Evaluate(0, seconds);
            float g = doc.ChannelCount > 1 ? doc.Evaluate(1, seconds) : r;
            float b = doc.ChannelCount > 2 ? doc.Evaluate(2, seconds) : r;
            float a = doc.ChannelCount > 3 ? doc.Evaluate(3, seconds) : 1f;
            return Color.FromArgb(ToByte(a), ToByte(LinearToSrgb(r)), ToByte(LinearToSrgb(g)), ToByte(LinearToSrgb(b)));
        }

        private static double LinearToSrgb(double c)
        {
            c = Math.Clamp(c, 0, 1);
            return c <= 0.0031308 ? c * 12.92 : 1.055 * Math.Pow(c, 1 / 2.4) - 0.055;
        }

        private static byte ToByte(double v) => (byte)Math.Round(Math.Clamp(v, 0, 1) * 255);

        public override void Render(DrawingContext context)
        {
            Rect bounds = new(Bounds.Size);
            CurveAssetDocument? doc = Document;
            if (doc == null || bounds.Width <= 0 || bounds.Height <= 0) { return; }

            // 市松(アルファの下地)。
            for (double y = 0; y < bounds.Height; y += CheckerSize)
            {
                for (double x = 0; x < bounds.Width; x += CheckerSize)
                {
                    bool light = ((int)(x / CheckerSize) + (int)(y / CheckerSize)) % 2 == 0;
                    context.FillRectangle(light ? CheckerLight : CheckerDark,
                        new Rect(x, y, Math.Min(CheckerSize, bounds.Width - x), Math.Min(CheckerSize, bounds.Height - y)));
                }
            }

            // x → tick は TimeViewport(カーブビューが PixelWidth を更新する)。未レイアウトなら帯の幅で代用。
            double viewWidth = doc.Time.PixelWidth > 0 ? doc.Time.PixelWidth : bounds.Width;
            double scale = viewWidth / bounds.Width;
            for (double x = 0; x < bounds.Width; x += SampleStep)
            {
                double tick = doc.Time.PixelToTick((x + SampleStep * 0.5) * scale);
                Color color = DisplayColorAt(doc, doc.Rate.TicksToSeconds(tick));
                context.FillRectangle(new SolidColorBrush(color), new Rect(x, 0, Math.Min(SampleStep, bounds.Width - x), bounds.Height));
            }
        }
    }
}
