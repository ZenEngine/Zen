using System.Collections.Generic;
using Avalonia;
using Avalonia.Media;

namespace ZenEditor.AssetTools;

/// <summary>
/// Shared vector fallback images. A fixed 24-unit canvas preserves padding and optical size
/// across list rows, thumbnails and future tab headers without bitmap decoding or file I/O.
/// Wire identities keep this UI layer independent of the individual asset modules.
/// </summary>
public static class AssetTypeIcons
{
    public static IImage Folder { get; } = Create("#B4B8BE",
        ("M3 5 H9 L11 7 H21 V9 H3 Z M3 11 H21 V20 H3 Z", true));

    public static IImage FolderOpen { get; } = Create("#B4B8BE",
        ("M3 5 H9 L11 7 H20 V9 H6 L3 18 Z M7 11 H23 L19 20 H3 Z", true));

    public static IImage Favorites { get; } = Create("#D2BD87",
        ("M12 3 L14.8 8.7 L21 9.6 L16.5 14 L17.6 20.2 L12 17.3 L6.4 20.2 L7.5 14 L3 9.6 L9.2 8.7 Z", false));

    public static IImage Document { get; } = Create("#B4B8BE",
        ("M6 3 H14 L19 8 V21 H6 Z M14 3 V8 H19 M9 12 H16 M9 16 H16", false));

    private static readonly Dictionary<AssetTypeId, IImage> Icons = new()
    {
        [AssetTypeId.Hash("Zen.Biome")] = Create("#9FBE91",
            ("M5 19 C1 10 10 5 21 3 C20 14 15 22 5 19 Z M3 22 L15 10", false)),
        [AssetTypeId.Hash("Zen.DataTable")] = Create("#97AEC7",
            ("M4 4 H20 V20 H4 Z M4 9 H20 M4 14.5 H20 M12 9 V20", false),
            ("M4 4 H20 V8 H4 Z", true)),
        [AssetTypeId.Hash("Zen.Prefab")] = Create("#7DCEE8",
            ("M12 2.8 L21 8 V17 L12 22 L3 17 V8 Z M3 8 L12 13 L21 8 M12 13 V22", false)),
        [AssetTypeId.Hash("Zen.Sequence")] = Create("#BAA7D6",
            ("M13 6 V22", false),
            ("M10.5 2 H15.5 L13 6 Z M3 8 H10 V11 H3 Z M6 16 H10 V19 H6 Z M16 14 H22 V17 H16 Z", true)),
        [AssetTypeId.Hash("Zen.Level")] = Create("#D2BD87",
            ("M7 12 L2 15 L12 21 L22 15 L17 12 M12 3 L17 6 V13 L12 16 L7 13 V6 Z M7 6 L12 9 L17 6 M12 9 V16", false)),
        [AssetTypeId.Hash("Zen.Terrain")] = Create("#8CB5AF",
            ("M2 20 L8 11 L11 14 L16 5 L22 20 Z M8 11 L15 18", false)),
        [AssetTypeId.Hash("Zen.Effect")] = Create("#DFA16F",
            ("M12 2 C14 7 8 9 10 13 C12 13 14 10 16 7 C16 11 21 14 19 18 C17 23 7 23 5 18 C2 12 9 8 12 2 Z M11 21 C8 18 11 16 12 14 C12 17 16 19 13 21", false)),
    };

    public static IImage Resolve(AssetTypeId typeId) => Icons.GetValueOrDefault(typeId) ?? Document;

    /// <summary>タブ等の任意表示用。未対応型には汎用ドキュメントを表示しない。</summary>
    public static IImage? ResolveOptional(AssetTypeId typeId) => Icons.GetValueOrDefault(typeId);

    public static IImage Level => Icons[AssetTypeId.Hash("Zen.Level")];

    private static DrawingImage Create(string color, params (string Path, bool Fill)[] parts)
    {
        var brush = new SolidColorBrush(Color.Parse(color));
        var pen = new Pen(brush, 1.65, lineCap: PenLineCap.Round, lineJoin: PenLineJoin.Round);
        var drawing = new DrawingGroup();
        // Transparent bounds keep narrow symbols from being stretched larger than the rest.
        drawing.Children.Add(new GeometryDrawing
        {
            Brush = Brushes.Transparent,
            Geometry = new RectangleGeometry(new Rect(0, 0, 24, 24)),
        });
        foreach (var part in parts)
        {
            drawing.Children.Add(new GeometryDrawing
            {
                Geometry = Geometry.Parse(part.Path),
                Brush = part.Fill ? brush : null,
                Pen = part.Fill ? null : pen,
            });
        }
        return new DrawingImage(drawing);
    }
}
