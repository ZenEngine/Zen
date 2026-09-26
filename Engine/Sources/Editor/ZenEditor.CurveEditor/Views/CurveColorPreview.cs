using System;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Media;
using Avalonia.Media.Immutable;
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
        // 不変ブラシ = スレッドを問わず作れる(SolidColorBrush は UI スレッド専用。静的初期化子で作ると、別スレッドが
        // この型に最初に触れたとき型初期化が失敗し、以後この型が使えなくなる)。
        private static readonly IBrush CheckerLight = new ImmutableSolidColorBrush(Color.FromRgb(0xCC, 0xCC, 0xCC));
        private static readonly IBrush CheckerDark = new ImmutableSolidColorBrush(Color.FromRgb(0x88, 0x88, 0x88));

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

        /// <summary>秒位置の表示色(<see cref="CurveAssetDocument.DisplayColorAt"/> を Avalonia の色へ)。テストからも使う。</summary>
        public static Color DisplayColorAt(CurveAssetDocument doc, double seconds)
        {
            (byte r, byte g, byte b, byte a) = doc.DisplayColorAt(seconds);
            return Color.FromArgb(a, r, g, b);
        }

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
                context.FillRectangle(new ImmutableSolidColorBrush(color), new Rect(x, 0, Math.Min(SampleStep, bounds.Width - x), bounds.Height));
            }
        }
    }
}
