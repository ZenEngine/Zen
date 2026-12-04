using Avalonia;
using Avalonia.Media;

namespace ZenEditor.UI;

/// <summary>コンポーネントの型名を共通の 24 単位ベクターへ解決する。表示名には依存しない。</summary>
public static class ComponentIcons
{
    public static IImage Generic { get; } = Create("#ADB6C2", "M12 3 L21 8 V17 L12 22 L3 17 V8 Z M3 8 L12 13 L21 8 M12 13 V22");
    private static readonly Dictionary<string, IImage> Icons = new(StringComparer.Ordinal)
    {
        ["Prefab"] = Create("#7DCEE8", "M12 3 L21 8 V17 L12 22 L3 17 V8 Z M3 8 L12 13 L21 8 M12 13 V22 M8 6 L17 11 V15"),
        ["TransformComponent"] = Create("#ADB6C2", "M6 18 V3 M3 6 L6 3 L9 6 M6 18 H21 M18 15 L21 18 L18 21 M6 18 L15 9 M11 9 H15 V13"),
        ["DirectionalLightComponent"] = Create("#E8C76A", "M8 3 A5 5 0 1 0 8 13 A5 5 0 1 0 8 3 M14 8 L22 16 M18 16 H22 V12 M8 15 L14 21 M10 21 H14 V17"),
        ["PointLightComponent"] = Create("#E8C76A", "M12 8 A4 4 0 1 0 12 16 A4 4 0 1 0 12 8 M12 2 V5 M12 19 V22 M2 12 H5 M19 12 H22 M5 5 L7 7 M17 17 L19 19 M5 19 L7 17 M17 7 L19 5"),
        ["SpotLightComponent"] = Create("#E8C76A", "M9 3 H15 L17 7 H7 Z M9 10 L3 21 H21 L15 10 M12 11 V16"),
        ["BoxColliderComponent"] = Create("#91C9A1", "M12 3 L21 8 V17 L12 22 L3 17 V8 Z M3 8 L12 13 L21 8 M12 13 V22 M3 17 L12 12 L21 17"),
        ["SphereColliderComponent"] = Create("#91C9A1", "M12 3 A9 9 0 1 0 12 21 A9 9 0 1 0 12 3 M12 3 C6 6 6 18 12 21 C18 18 18 6 12 3 M3 12 C7 8 17 8 21 12 C17 16 7 16 3 12"),
        ["CapsuleColliderComponent"] = Create("#91C9A1", "M6 8 A6 6 0 0 1 18 8 V16 A6 6 0 0 1 6 16 Z M6 8 C9 12 15 12 18 8 M6 16 C9 12 15 12 18 16"),
        ["MeshColliderComponent"] = Create("#91C9A1", "M3 19 L7 4 L18 6 L22 19 Z M3 19 L13 13 L7 4 M13 13 L18 6 M13 13 L22 19"),
        ["RigidBodyComponent"] = Create("#91C9A1", "M9 7 V4 H15 V7 M7 8 H17 L21 21 H3 Z M10 12 H14"),
        ["CharacterControllerComponent"] = Create("#91C9A1", "M12 2 A3 3 0 1 0 12 8 A3 3 0 1 0 12 2 M5 11 H19 M12 8 V15 L7 22 M12 15 L17 22"),
        ["CameraComponent"] = Create("#9DBFE3", "M3 7 H15 V19 H3 Z M15 11 L22 7 V19 L15 15 Z M6 4 H12"),
        ["StaticMeshComponent"] = Create("#9DBFE3", "M12 3 L21 8 V17 L12 22 L3 17 V8 Z M3 8 L12 13 L21 8 M12 13 V22"),
        ["SkinnedMeshComponent"] = Create("#9DBFE3", "M4 4 H8 V8 H4 Z M16 16 H20 V20 H16 Z M8 6 L18 16 M6 8 L16 18"),
        ["TerrainComponent"] = Create("#9CBD87", "M2 21 L8 10 L12 15 L16 4 L22 21 Z M14 9 L18 9"),
        ["TerrainPatchComponent"] = Create("#9CBD87", "M3 7 H21 V20 H3 Z M3 16 L8 10 L13 16 L17 12 L21 16"),
        ["SplineComponent"] = Create("#9CBD87", "M3 19 C3 2 21 22 21 5 M2 17 H6 V21 H2 Z M18 3 H22 V7 H18 Z"),
        ["TerrainSplineComponent"] = Create("#9CBD87", "M3 21 C3 7 19 17 19 3 M7 21 C7 11 23 21 23 3 M2 7 L6 3 L10 7"),
        ["OceanComponent"] = Create("#77C4D5", "M2 7 Q5 3 8 7 T14 7 T20 7 M2 13 Q5 9 8 13 T14 13 T20 13 M2 19 Q5 15 8 19 T14 19 T20 19"),
        ["SkyAtmosphereComponent"] = Create("#77C4D5", "M3 17 H21 M6 14 A6 6 0 0 1 18 14 M12 2 V5 M3 6 L5 8 M21 6 L19 8 M3 21 H21"),
        ["VolumetricCloudComponent"] = Create("#77C4D5", "M7 19 A5 5 0 0 1 5 9 A7 7 0 0 1 18 8 A5.5 5.5 0 0 1 18 19 Z"),
        ["VolumetricFogComponent"] = Create("#77C4D5", "M3 6 H17 M7 10 H21 M2 14 H18 M6 18 H22"),
        ["FogVolumeComponent"] = Create("#77C4D5", "M3 3 H21 V21 H3 Z M6 8 H16 M9 12 H18 M6 16 H15"),
        ["ReflectionProbeComponent"] = Create("#AFA4DC", "M12 3 L21 12 L12 21 L3 12 Z M12 7 V17 M7 12 H17"),
        ["DecalComponent"] = Create("#AFA4DC", "M4 14 L12 10 L21 15 L13 21 Z M12 2 V12 M8 8 L12 12 L16 8"),
        ["EffectComponent"] = Create("#DFA16F", "M12 2 L14 9 L21 12 L14 14 L12 22 L10 14 L3 12 L10 9 Z M20 3 V7 M18 5 H22"),
        ["ScriptComponent"] = Create("#AFA4DC", "M8 6 L2 12 L8 18 M16 6 L22 12 L16 18 M14 3 L10 21"),
        ["AnimationComponent"] = Create("#AFA4DC", "M3 4 H21 V20 H3 Z M3 8 H21 M8 4 V8 M16 4 V8 M9 11 L16 14 L9 18 Z"),
        ["GroomComponent"] = Create("#DFA16F", "M4 21 C11 15 2 4 10 3 M9 21 C17 12 8 3 15 3 M14 21 C23 12 15 4 21 3"),
        ["BiomeComponent"] = Create("#9CBD87", "M4 20 C1 10 12 4 21 3 C20 15 13 22 4 20 Z M3 22 L15 10"),
        ["FoliageScatterComponent"] = Create("#9CBD87", "M7 21 V10 M7 15 L2 10 M7 12 L12 7 M17 21 V5 M17 12 L12 7 M17 9 L22 4"),
        ["FoliagePaintedComponent"] = Create("#9CBD87", "M4 21 V8 M4 13 L9 8 M11 18 L19 3 L22 5 L14 20 Z M11 18 L9 22 L14 20"),
        ["PlacedInstancesComponent"] = Create("#9CBD87", "M3 3 H10 V10 H3 Z M14 3 H21 V10 H14 Z M3 14 H10 V21 H3 Z M14 14 H21 V21 H14 Z"),
        ["PlayerStartComponent"] = Create("#9DBFE3", "M5 22 V3 M5 3 H20 L16 7 L20 11 H5 M2 22 H9"),
        ["PlayerInputComponent"] = Create("#9DBFE3", "M6 7 H18 L22 19 H17 L14 15 H10 L7 19 H2 Z M6 10 V14 M4 12 H8 M17 10 V11 M19 13 V14"),
        ["PostProcessEffectComponent"] = Create("#AFA4DC", "M3 5 H21 M3 12 H21 M3 19 H21 M8 2 V8 M16 9 V15 M10 16 V22"),
    };

    public static IImage Resolve(string? typeName) =>
        typeName != null && Icons.TryGetValue(typeName, out var icon) ? icon : Generic;

    public static bool HasIcon(string typeName) => Icons.ContainsKey(typeName);

    private static IImage Create(string color, string path)
    {
        var drawing = new DrawingGroup();
        // 余白を含む固定キャンバスで、細い図柄も他と同じ倍率で表示する。
        drawing.Children.Add(new GeometryDrawing { Brush = Brushes.Transparent,
            Geometry = new RectangleGeometry(new Rect(0, 0, 24, 24)) });
        drawing.Children.Add(new GeometryDrawing { Geometry = Geometry.Parse(path),
            Pen = new Pen(new SolidColorBrush(Color.Parse(color)), 1.65,
                lineCap: PenLineCap.Round, lineJoin: PenLineJoin.Round) });
        return new DrawingImage(drawing);
    }
}
