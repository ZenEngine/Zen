using Avalonia;
using Avalonia.Controls;
using Avalonia.Controls.Documents;
using Avalonia.Media;

namespace ZenEditor.Controls;

public enum TerrainToolIconKind { Select, Raise, Lower, Flatten, Smooth, Erase, Paint, Foliage }

/// <summary>Terrain brush pictograms on a shared 24-unit canvas; inherit the button's theme color.</summary>
public sealed class TerrainToolIcon : Control
{
    public static readonly StyledProperty<TerrainToolIconKind> KindProperty =
        AvaloniaProperty.Register<TerrainToolIcon, TerrainToolIconKind>(nameof(Kind));
    public static readonly StyledProperty<IBrush?> ForegroundProperty =
        TextElement.ForegroundProperty.AddOwner<TerrainToolIcon>();

    public TerrainToolIconKind Kind { get => GetValue(KindProperty); set => SetValue(KindProperty, value); }
    public IBrush? Foreground { get => GetValue(ForegroundProperty); set => SetValue(ForegroundProperty, value); }

    private static readonly Geometry Cursor = Geometry.Parse("M5 2 L5 19 L9 15 L12 22 L15 20.5 L12 14 H19 Z");
    private static readonly Geometry UpArrow = Geometry.Parse("M12 2 L16 6 H13 V10 H11 V6 H8 Z");
    private static readonly Geometry DownArrow = Geometry.Parse("M11 2 H13 V6 H16 L12 10 L8 6 H11 Z");
    private static readonly Geometry Hill = Geometry.Parse("M3 21 C7 21 7 13 12 13 C17 13 17 21 21 21");
    private static readonly Geometry Valley = Geometry.Parse("M3 14 C7 14 7 21 12 21 C17 21 17 14 21 14");
    private static readonly Geometry Plateau = Geometry.Parse("M3 21 L7 15 H17 L21 21 M3 12 H21");
    private static readonly Geometry Rough = Geometry.Parse("M3 9 L6 5 L9 10 L13 4 L17 9 L21 6");
    private static readonly Geometry Smooth = Geometry.Parse("M3 19 C6 19 7 14 11 14 C15 14 16 19 21 19");
    private static readonly Geometry Eraser = Geometry.Parse("M4 13 L14 3 L21 10 L11 20 H8 Z M9 8 L16 15 M13 21 H22");
    private static readonly Geometry PaintBrush = Geometry.Parse("M14 3 L21 10 L11 20 C9 22 5 22 4 19 C6 18 6 15 8 13 Z M8 13 L14 19");
    private static readonly Geometry PaintDots = Geometry.Parse("M4 5 A1 1 0 1 0 4 5.01 M8 3 A1 1 0 1 0 8 3.01 M3 10 A1 1 0 1 0 3 10.01");
    private static readonly Geometry Tree = Geometry.Parse("M12 3 L6 11 H9 L5 16 H11 V21 H13 V16 H19 L15 11 H18 Z");

    static TerrainToolIcon() => AffectsRender<TerrainToolIcon>(KindProperty, ForegroundProperty);

    protected override Size MeasureOverride(Size availableSize) => new(20, 20);

    public override void Render(DrawingContext context)
    {
        base.Render(context);
        double size = System.Math.Min(Bounds.Width, Bounds.Height);
        if (size <= 0) return;
        var brush = Foreground ?? Brushes.LightGray;
        var pen = new Pen(brush, 1.8, lineCap: PenLineCap.Round, lineJoin: PenLineJoin.Round);
        using var transform = context.PushTransform(Matrix.CreateScale(size / 24, size / 24)
            * Matrix.CreateTranslation((Bounds.Width - size) / 2, (Bounds.Height - size) / 2));
        switch (Kind)
        {
            case TerrainToolIconKind.Select:
                context.DrawGeometry(brush, null, Cursor);
                break;
            case TerrainToolIconKind.Raise:
                context.DrawGeometry(brush, null, UpArrow);
                context.DrawGeometry(null, pen, Hill);
                break;
            case TerrainToolIconKind.Lower:
                context.DrawGeometry(brush, null, DownArrow);
                context.DrawGeometry(null, pen, Valley);
                break;
            case TerrainToolIconKind.Flatten:
                context.DrawGeometry(brush, null, DownArrow);
                context.DrawGeometry(null, pen, Plateau);
                break;
            case TerrainToolIconKind.Smooth:
                using (context.PushOpacity(0.5)) context.DrawGeometry(null, pen, Rough);
                context.DrawGeometry(null, pen, Smooth);
                break;
            case TerrainToolIconKind.Erase:
                context.DrawGeometry(null, pen, Eraser);
                break;
            case TerrainToolIconKind.Paint:
                context.DrawGeometry(null, pen, PaintBrush);
                context.DrawGeometry(brush, null, PaintDots);
                break;
            case TerrainToolIconKind.Foliage:
                context.DrawGeometry(null, pen, Tree);
                break;
        }
    }
}
