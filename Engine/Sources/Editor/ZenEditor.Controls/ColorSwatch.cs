using Avalonia;
using Avalonia.Media;
using Avalonia.Media.Immutable;

namespace ZenEditor.Controls
{
    /// <summary>
    /// 色プレビュー用スウォッチ。左半分は不透明で色そのもの、右半分はアルファを掛けた色を
    /// 市松模様の上に重ねる(不透明度を一目で確認できる)。色は sRGB 表示色。
    /// </summary>
    public class ColorSwatch : Avalonia.Controls.Control
    {
        public static readonly StyledProperty<Color> ColorProperty =
            AvaloniaProperty.Register<ColorSwatch, Color>(nameof(Color), Colors.White);

        private const double CornerRadius = 3.0;

        private static readonly ImmutablePen BorderPen = new(new ImmutableSolidColorBrush(Color.FromRgb(0x1A, 0x1A, 0x1A)), 1);

        static ColorSwatch()
        {
            AffectsRender<ColorSwatch>(ColorProperty);
        }

        public Color Color { get => GetValue(ColorProperty); set => SetValue(ColorProperty, value); }

        public override void Render(DrawingContext context)
        {
            var rect = new Rect(Bounds.Size).Deflate(0.5);
            if (rect.Width < 2 || rect.Height < 2)
            {
                return;
            }
            var rr = new RoundedRect(rect, CornerRadius);
            Color c = Color;
            using (context.PushClip(rr))
            {
                var left = new Rect(rect.X, rect.Y, rect.Width / 2, rect.Height);
                var right = new Rect(rect.X + rect.Width / 2, rect.Y, rect.Width / 2, rect.Height);
                context.FillRectangle(new ImmutableSolidColorBrush(Color.FromRgb(c.R, c.G, c.B)), left);
                ColorGradientSlider.DrawCheckerboard(context, right);
                context.FillRectangle(new ImmutableSolidColorBrush(c), right);
            }
            context.DrawRectangle(null, BorderPen, rr);
        }
    }
}
