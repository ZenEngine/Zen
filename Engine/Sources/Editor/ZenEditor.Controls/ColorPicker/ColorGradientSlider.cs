using System;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Data;
using Avalonia.Input;
using Avalonia.Layout;
using Avalonia.Media;
using Avalonia.Media.Immutable;

namespace ZenEditor.Controls
{
    /// <summary>
    /// 色チャンネル 1 本を編集する帯スライダ。背景に「この軸を動かすと得られる色」の
    /// グラデーション(<see cref="TrackBrush"/>)を敷き、つまみ位置が現在値。
    /// アルファ編集用に市松模様の下地(<see cref="ShowCheckerboard"/>)も敷ける。
    /// 縦向きは下=0 / 上=最大。
    /// </summary>
    public class ColorGradientSlider : Control
    {
        public static readonly StyledProperty<double> ValueProperty =
            AvaloniaProperty.Register<ColorGradientSlider, double>(
                nameof(Value), defaultBindingMode: BindingMode.TwoWay);

        public static readonly StyledProperty<double> MaximumProperty =
            AvaloniaProperty.Register<ColorGradientSlider, double>(nameof(Maximum), 1.0);

        public static readonly StyledProperty<Orientation> OrientationProperty =
            AvaloniaProperty.Register<ColorGradientSlider, Orientation>(nameof(Orientation), Orientation.Horizontal);

        public static readonly StyledProperty<IBrush?> TrackBrushProperty =
            AvaloniaProperty.Register<ColorGradientSlider, IBrush?>(nameof(TrackBrush));

        public static readonly StyledProperty<bool> ShowCheckerboardProperty =
            AvaloniaProperty.Register<ColorGradientSlider, bool>(nameof(ShowCheckerboard));

        private const double CornerRadius = 3.0;
        private const double ThumbInset = 3.0; // つまみ中心の可動域を端から寄せる量

        private static readonly ImmutableSolidColorBrush CheckerDark = new(Color.FromRgb(0x66, 0x66, 0x66));
        private static readonly ImmutableSolidColorBrush CheckerLight = new(Color.FromRgb(0x99, 0x99, 0x99));
        /// <summary>帯の枠色(既定は ZenControlsBorderBrush リソース = ホストのパレットに追従)。</summary>
        public static readonly StyledProperty<IBrush?> BorderBrushProperty =
            AvaloniaProperty.Register<ColorGradientSlider, IBrush?>(nameof(BorderBrush));

        // つまみの縁取りは色の上に置く半透明黒(テーマ色ではなく可読性のための固定値)。
        private static readonly ImmutablePen ThumbOutline = new(new ImmutableSolidColorBrush(Color.FromArgb(0xC0, 0, 0, 0)), 1);

        private bool _dragging;

        static ColorGradientSlider()
        {
            AffectsRender<ColorGradientSlider>(
                ValueProperty, MaximumProperty, OrientationProperty, TrackBrushProperty, ShowCheckerboardProperty,
                BorderBrushProperty);
        }

        public ColorGradientSlider()
        {
            ControlResources.Ensure();
            this.Bind(BorderBrushProperty, this.GetResourceObservable("ZenControlsBorderBrush"));
        }

        public IBrush? BorderBrush { get => GetValue(BorderBrushProperty); set => SetValue(BorderBrushProperty, value); }

        public double Value { get => GetValue(ValueProperty); set => SetValue(ValueProperty, value); }
        public double Maximum { get => GetValue(MaximumProperty); set => SetValue(MaximumProperty, value); }
        public Orientation Orientation { get => GetValue(OrientationProperty); set => SetValue(OrientationProperty, value); }
        public IBrush? TrackBrush { get => GetValue(TrackBrushProperty); set => SetValue(TrackBrushProperty, value); }
        public bool ShowCheckerboard { get => GetValue(ShowCheckerboardProperty); set => SetValue(ShowCheckerboardProperty, value); }

        public override void Render(DrawingContext context)
        {
            var rect = new Rect(Bounds.Size).Deflate(0.5);
            if (rect.Width < 2 || rect.Height < 2)
            {
                return;
            }
            var rr = new RoundedRect(rect, CornerRadius);

            if (ShowCheckerboard)
            {
                using (context.PushClip(rr))
                {
                    DrawCheckerboard(context, rect);
                }
            }
            context.DrawRectangle(TrackBrush, BorderBrush is { } border ? new ImmutablePen(border.ToImmutable(), 1) : null, rr);

            // つまみ: 帯を横切る細い丸角バー(白地+黒縁でどんな背景色でも見える)。
            double t = Maximum <= 0 ? 0 : Math.Clamp(Value / Maximum, 0, 1);
            Rect thumb;
            if (Orientation == Orientation.Horizontal)
            {
                double x = rect.X + ThumbInset + t * (rect.Width - ThumbInset * 2);
                thumb = new Rect(x - 2.5, rect.Y + 1, 5, rect.Height - 2);
            }
            else
            {
                double y = rect.Bottom - ThumbInset - t * (rect.Height - ThumbInset * 2);
                thumb = new Rect(rect.X + 1, y - 2.5, rect.Width - 2, 5);
            }
            context.DrawRectangle(Brushes.White, ThumbOutline, new RoundedRect(thumb, 2));
        }

        /// <summary>アルファ表示用の市松模様をベタ描き(帯は小さいので矩形ループで十分)。</summary>
        internal static void DrawCheckerboard(DrawingContext context, Rect rect)
        {
            const double cell = 4.0;
            context.FillRectangle(CheckerLight, rect);
            int cols = (int)Math.Ceiling(rect.Width / cell);
            int rows = (int)Math.Ceiling(rect.Height / cell);
            for (int cy = 0; cy < rows; cy++)
            {
                for (int cx = (cy & 1); cx < cols; cx += 2)
                {
                    var r = new Rect(rect.X + cx * cell, rect.Y + cy * cell, cell, cell);
                    context.FillRectangle(CheckerDark, r.Intersect(rect));
                }
            }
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
            double t;
            if (Orientation == Orientation.Horizontal)
            {
                double span = Bounds.Width - ThumbInset * 2;
                t = span <= 0 ? 0 : (p.X - ThumbInset) / span;
            }
            else
            {
                double span = Bounds.Height - ThumbInset * 2;
                t = span <= 0 ? 0 : 1.0 - (p.Y - ThumbInset) / span;
            }
            Value = Math.Clamp(t, 0, 1) * Maximum;
        }
    }
}
