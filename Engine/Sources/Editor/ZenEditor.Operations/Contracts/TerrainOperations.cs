using System.Collections.Generic;

namespace ZenEditor.Operations.Contracts
{
    /// <summary>
    /// <c>zen terrain.import-heightmap &lt;assetPath&gt; &lt;file&gt; [--material-ids &lt;png&gt;]</c> —
    /// 既存の Terrain アセットへハイトマップ(.exr/.png/.r16)とマテリアル ID マップ(PNG)を取り込んで保存する。
    /// エディタの「Import Heightmap…」と同じ実装(TerrainSourceImport)。
    /// </summary>
    [Operation("terrain.import-heightmap", Description = "Import a heightmap (.exr/.png/.r16) into an existing Terrain asset",
        Target = OperationTarget.Headless, TimeoutSeconds = 120)]
    public sealed record TerrainImportHeightmapRequest : IOperationRequest<TerrainImportHeightmapResponse>
    {
        [Argument(Description = "Virtual path of the Terrain asset (create it first with New Asset → Terrain)")]
        public string AssetPath { get; init; } = string.Empty;

        [Argument(Description = "Heightmap file (.exr float / .png 16-bit / .r16 raw)")]
        [LocalFile]
        public string File { get; init; } = string.Empty;

        [Option("material-ids", Description = "Optional material ID map (PNG, same size as the heightmap)")]
        [LocalFile]
        public string? MaterialIds { get; init; }

        [Option("height-scale", Description = "Height scale in meters (R16/PNG: 0..1 -> 0..scale). Omit to keep the asset's value")]
        public double? HeightScale { get; init; }

        [Option("height-offset", Description = "Height offset in meters. Omit to keep the asset's value")]
        public double? HeightOffset { get; init; }
    }

    public sealed record TerrainImportHeightmapResponse(string AssetPath, string Format, int Width, int Height) : IHasSummary
    {
        public string Summary => $"Imported heightmap into {AssetPath}: {Format} {Width}x{Height}";
    }

    // ---- 名前付き属性(ProceduralLandscape.md §13.11)----

    /// <summary><c>zen terrain.attributes [--set '&lt;json&gt;'] [--add &lt;name&gt; --kind Weight|Id|Vector2 --slot n] [--remove &lt;name&gt;]</c> — プロジェクトの属性表。</summary>
    [Operation("terrain.attributes", Description = "List or edit the project's terrain attribute table (named/typed WorldData paint layers: Weight / Id / Vector2 on paint slots 0..3). Placement graphs and the paint brush refer to attributes by name — Docs/Design/ProceduralLandscape.md §13.11",
        Target = OperationTarget.Headless, ReadOnly = false, TimeoutSeconds = 30)]
    public sealed record TerrainAttributesRequest : IOperationRequest<TerrainAttributesResponse>
    {
        [Option("set", Description = "Replace the whole table with this JSON: {\"Attributes\":[{\"Name\":\"Density\",\"Kind\":\"Weight\",\"Slot\":0,\"Default\":0}, ...]}")]
        public string? Set { get; init; }

        [Option("add", Description = "Add (or update) one attribute by name; combine with --kind / --slot / --default")]
        public string? Add { get; init; }

        [Option("kind", Description = "Weight (0..1 weight) / Id (category 0..255) / Vector2 (direction, takes 2 slots)")]
        public string? Kind { get; init; }

        [Option("slot", Description = "First paint slot 0..3")]
        public int? Slot { get; init; }

        [Option("default", Description = "Default value 0..255 for unpainted texels")]
        public int? Default { get; init; }

        [Option("remove", Description = "Remove one attribute by name")]
        public string? Remove { get; init; }
    }

    public sealed record TerrainAttributeDto(string Name, string Kind, int Slot, int SlotCount, int Default, string Description);

    public sealed record TerrainAttributesResponse(IReadOnlyList<TerrainAttributeDto> Attributes, string? File, bool Changed) : IHasSummary
    {
        public string Summary
        {
            get
            {
                var lines = new List<string> { $"{Attributes.Count} attribute(s){(Changed ? " (saved)" : string.Empty)}{(File != null ? " — " + File : string.Empty)}" };
                foreach (TerrainAttributeDto a in Attributes)
                {
                    lines.Add($"  {a.Name}: {a.Kind} slot {a.Slot}{(a.SlotCount > 1 ? "-" + (a.Slot + a.SlotCount - 1) : string.Empty)} default {a.Default}{(a.Description.Length > 0 ? " — " + a.Description : string.Empty)}");
                }
                return string.Join(System.Environment.NewLine, lines);
            }
        }
    }

    // ---- バイオーム表(ProceduralLandscape.md §5.1)----

    /// <summary><c>zen terrain.biomes [--attribute &lt;Id 属性&gt;] [--add &lt;name&gt; --id n --color #RRGGBB --description text] [--remove &lt;name&gt;] [--set '&lt;json&gt;']</c></summary>
    [Operation("terrain.biomes", Description = "List or edit the project's biome table: biome = spatial meaning (Forest / Wetland …) painted as an id into an Id attribute. Vegetation sets refer to a biome by name and grow only where it is painted — Docs/Design/ProceduralLandscape.md §5.1",
        Target = OperationTarget.Headless, ReadOnly = false, TimeoutSeconds = 30)]
    public sealed record TerrainBiomesRequest : IOperationRequest<TerrainBiomesResponse>
    {
        [Option("set", Description = "Replace the whole table with this JSON: {\"Attribute\":\"Ecotope\",\"Biomes\":[{\"Name\":\"Forest\",\"Id\":1,\"Color\":\"#3E7A3A\"}, ...]}")]
        public string? Set { get; init; }

        [Option("attribute", Description = "Id attribute (terrain.attributes) that stores the biome id. Empty string = the dedicated BiomeId layer (no paint tools)")]
        public string? Attribute { get; init; }

        [Option("add", Description = "Add (or update) one biome by name; combine with --id / --color / --description (a new biome gets the lowest free id)")]
        public string? Add { get; init; }

        [Option("id", Description = "Biome id 1..254 (0 = no biome, 255 = reserved)")]
        public int? Id { get; init; }

        [Option("color", Description = "Legend / heat-map color #RRGGBB")]
        public string? Color { get; init; }

        [Option("description", Description = "Free text")]
        public string? Description { get; init; }

        [Option("remove", Description = "Remove one biome by name")]
        public string? Remove { get; init; }
    }

    public sealed record TerrainBiomeDto(string Name, int Id, string Color, string Description);

    public sealed record TerrainBiomesResponse(string Attribute, int StorageLayer, IReadOnlyList<TerrainBiomeDto> Biomes, string? File, bool Changed) : IHasSummary
    {
        public string Summary
        {
            get
            {
                string storage = Attribute.Length > 0 ? $"attribute \"{Attribute}\" (layer {StorageLayer})" : $"dedicated BiomeId layer ({StorageLayer})";
                var lines = new List<string> { $"{Biomes.Count} biome(s) stored in {storage}{(Changed ? " (saved)" : string.Empty)}{(File != null ? " — " + File : string.Empty)}" };
                foreach (TerrainBiomeDto b in Biomes)
                {
                    lines.Add($"  {b.Name}: id {b.Id} {b.Color}{(b.Description.Length > 0 ? " — " + b.Description : string.Empty)}");
                }
                return string.Join(System.Environment.NewLine, lines);
            }
        }
    }

    /// <summary><c>zen terrain.paint &lt;terrainAsset&gt; &lt;attribute&gt; (--image mask.png | --value 0..1) [--mode set|add|sub|max|min] [--rect x0,z0,x1,z1]</c></summary>
    [Operation("terrain.paint", Description = "Write a terrain field's hand-painted row (the top one; created if missing) from a grayscale image and/or a constant, over the whole terrain or a texel rectangle. Mode set = overwrite with the value (independent of the rows below) / clear = drop the hand edit and go back to the result below. The image is stretched to the terrain source grid (0.5 m texels) — TerrainFields.md §3.3",
        Target = OperationTarget.Headless, ReadOnly = false, TimeoutSeconds = 120)]
    public sealed record TerrainPaintRequest : IOperationRequest<TerrainPaintResponse>
    {
        [Argument(Description = "Virtual path of the Terrain asset")]
        public string AssetPath { get; init; } = string.Empty;

        [Argument(Description = "Attribute name from terrain.attributes (Vector2: add --component x|y)")]
        public string Attribute { get; init; } = string.Empty;

        [Option("image", Description = "8-bit grayscale PNG (any size; stretched to the terrain grid). Multiplied by --value when both are given")]
        [LocalFile]
        public string? Image { get; init; }

        [Option("value", Description = "Constant 0..1 (255 = 1.0) when no image; multiplier when an image is given")]
        public double? Value { get; init; }

        [Option("biome", Description = "Paint this biome (terrain.biomes name): the value becomes its id. The attribute argument must be the biome table's storage attribute")]
        public string? Biome { get; init; }

        [Option("mode", Description = "set (default: overwrite with the value) / clear (remove the hand edit = back to the rows below)")]
        public string Mode { get; init; } = "set";

        [Option("rect", Description = "Texel rectangle [x0, z0, x1, z1] (half-open). Default: whole terrain. CLI: --rect 0,0,64,64")]
        public int[]? Rect { get; init; }

        [Option("component", Description = "Vector2 attributes: x (default) or y")]
        public string Component { get; init; } = "x";

        [Option("flip-y", Description = "Flip the image vertically (image row 0 = far edge / +Z)")]
        public bool FlipY { get; init; }

        [Option("no-save", Description = "Apply in memory only (editor) / do not write the file (headless dry-ish run)")]
        public bool NoSave { get; init; }
    }

    public sealed record TerrainPaintResponse(string AssetPath, string Attribute, int Slot, int Touched, int Width, int Height, bool Saved, string Host) : IHasSummary
    {
        public string Summary => $"Painted \"{Attribute}\" (slot {Slot}) on {AssetPath}: {Touched} texels changed of {Width}x{Height}{(Saved ? " (saved)" : " (not saved)")} [{Host}]";
    }

    /// <summary><c>zen terrain.layers &lt;terrainAsset&gt; [--set &lt;name|id&gt; --visible/--locked/--alpha/--unit/--weight-alpha/--rename] [--add-paint &lt;name&gt;] [--remove &lt;name|id&gt;]</c></summary>
    [Operation("terrain.layers", Description = "List the terrain's edit layers (order = composition order, generated Road/River/Spline layers included) or change one layer's visibility / lock / opacity / height unit / name, add a paint layer, or remove a layer — ProceduralLandscape.md §3.2 / §13.12",
        Target = OperationTarget.Headless, ReadOnly = false, TimeoutSeconds = 60)]
    public sealed record TerrainLayersRequest : IOperationRequest<TerrainLayersResponse>
    {
        [Argument(Description = "Virtual path of the Terrain asset")]
        public string AssetPath { get; init; } = string.Empty;

        [Option("set", Description = "Layer to change (name or id)")]
        public string? Set { get; init; }

        [Option("visible", Description = "Show (true) / hide (false) the layer")]
        public bool? Visible { get; init; }

        [Option("locked", Description = "Lock (true) / unlock (false) the layer")]
        public bool? Locked { get; init; }

        [Option("alpha", Description = "Height opacity −1..1")]
        public double? Alpha { get; init; }

        [Option("unit", Description = "Height unit in meters per int16 step (default 0.01)")]
        public double? Unit { get; init; }

        [Option("weight-alpha", Description = "Material weight opacity 0..1")]
        public double? WeightAlpha { get; init; }

        [Option("rename", Description = "New name for the layer")]
        public string? Rename { get; init; }

        [Option("add-paint", Description = "Add a new paint layer with this name (appended = applied last)")]
        public string? AddPaint { get; init; }

        [Option("remove", Description = "Remove a layer (name or id)")]
        public string? Remove { get; init; }

        [Option("no-save", Description = "Do not save the asset after the change")]
        public bool NoSave { get; init; }
    }

    public sealed record TerrainLayerDto(string Id, string Name, string Kind, bool Visible, bool Locked, double HeightAlpha, double HeightUnit, double WeightAlpha, int Order);

    [Operation("terrain.field-rows", Description = "List or edit a terrain field's stack rows (hand-painted / reference / volumes; order = composition order): add a hand-painted row or a reference row (Slope / Height mapped by a range), change visibility / lock / name / range, move, or remove — TerrainFields.md §3",
        Target = OperationTarget.Headless, ReadOnly = false, TimeoutSeconds = 60)]
    public sealed record TerrainFieldRowsRequest : IOperationRequest<TerrainFieldRowsResponse>
    {
        [Argument(Description = "Virtual path of the Terrain asset")]
        public string AssetPath { get; init; } = string.Empty;

        [Option("attribute", Description = "Field (attribute name) to list / add to / look rows up in")]
        public string? Attribute { get; init; }

        [Option("add-paint", Description = "Add a hand-painted row on top of --attribute")]
        public bool AddPaint { get; init; }

        [Option("add-reference", Description = "Add a reference row on top of --attribute: Slope (degrees) or Height (m)")]
        public string? AddReference { get; init; }

        [Option("set", Description = "Row to change (id or name)")]
        public string? Set { get; init; }

        [Option("visible", Description = "Show (true) / hide (false) the row")]
        public bool? Visible { get; init; }

        [Option("locked", Description = "Lock (true) / unlock (false) a hand-painted row")]
        public bool? Locked { get; init; }

        [Option("rename", Description = "New name for the row")]
        public string? Rename { get; init; }

        [Option("in-min", Description = "Reference: source value mapped to --out-min (degrees / m)")]
        public double? InMin { get; init; }

        [Option("in-max", Description = "Reference: source value mapped to --out-max")]
        public double? InMax { get; init; }

        [Option("out-min", Description = "Reference: output at --in-min (0..1)")]
        public double? OutMin { get; init; }

        [Option("out-max", Description = "Reference: output at --in-max (0..1)")]
        public double? OutMax { get; init; }

        [Option("move-up", Description = "Move a row up within its field (applied later)")]
        public string? MoveUp { get; init; }

        [Option("move-down", Description = "Move a row down within its field (applied earlier)")]
        public string? MoveDown { get; init; }

        [Option("remove", Description = "Remove a row (id or name)")]
        public string? Remove { get; init; }

        [Option("no-save", Description = "Do not save the asset after the change")]
        public bool NoSave { get; init; }
    }

    public sealed record TerrainFieldRowDto(string Id, string Field, string Kind, string Name, bool Visible, bool Locked,
        string Source, double InMin, double InMax, double OutMin, double OutMax, int Order);

    public sealed record TerrainFieldRowsResponse(string AssetPath, IReadOnlyList<TerrainFieldRowDto> Rows, IReadOnlyList<string> Changed, bool Saved, string Host) : IHasSummary
    {
        public string Summary
        {
            get
            {
                var lines = new List<string> { $"{AssetPath}: {Rows.Count} field row(s){(Changed.Count > 0 ? " — " + string.Join("; ", Changed) + (Saved ? " (saved)" : " (not saved)") : string.Empty)} [{Host}]" };
                for (int i = Rows.Count - 1; i >= 0; i--)
                {
                    TerrainFieldRowDto r = Rows[i];
                    string range = r.Kind == "Reference" ? $" {r.Source} {r.InMin:0.##}..{r.InMax:0.##} -> {r.OutMin:0.##}..{r.OutMax:0.##}" : string.Empty;
                    lines.Add($"  [{r.Order}] {r.Field} / {r.Name} ({r.Kind}){range}{(r.Visible ? "" : " hidden")}{(r.Locked ? " locked" : "")} id {r.Id}");
                }
                return string.Join(System.Environment.NewLine, lines);
            }
        }
    }

    public sealed record TerrainLayersResponse(string AssetPath, IReadOnlyList<TerrainLayerDto> Layers, IReadOnlyList<string> Changed, bool Saved, string Host) : IHasSummary
    {
        public string Summary
        {
            get
            {
                var lines = new List<string> { $"{AssetPath}: {Layers.Count} layer(s){(Changed.Count > 0 ? " — changed " + string.Join(", ", Changed) + (Saved ? " (saved)" : " (not saved)") : string.Empty)} [{Host}]" };
                for (int i = Layers.Count - 1; i >= 0; i--)
                {
                    TerrainLayerDto l = Layers[i];
                    lines.Add($"  [{l.Order}] {l.Name} ({l.Kind}){(l.Visible ? "" : " hidden")}{(l.Locked ? " locked" : "")} alpha {l.HeightAlpha:0.##} unit {l.HeightUnit:0.###} weight {l.WeightAlpha:0.##} id {l.Id}");
                }
                return string.Join(System.Environment.NewLine, lines);
            }
        }
    }

    /// <summary><c>zen terrain.sample &lt;terrainAsset&gt; "x,z;x,z;..." [--translation x,y,z]</c> — cook して高さと属性を読む(自己確認用)。</summary>
    [Operation("terrain.sample", Description = "Cook the terrain in-process and read the composed height (m, world Y) and every named attribute value at world XZ points. Use it to verify what a paint / spline / layer change did — ProceduralLandscape.md §13.12",
        Target = OperationTarget.Headless, ReadOnly = true, TimeoutSeconds = 300)]
    public sealed record TerrainSampleRequest : IOperationRequest<TerrainSampleResponse>
    {
        [Argument(Description = "Virtual path of the Terrain asset")]
        public string AssetPath { get; init; } = string.Empty;

        [Argument(Description = "World points [[x, z], ...] in meters (a third number per point is allowed: [x, y, z] uses x and z). CLI: \"120.5,64;200,80\"")]
        public double[][] Points { get; init; } = System.Array.Empty<double[]>();

        [Option("translation", Description = "World translation of the terrain entity [x, y, z] (default 0,0,0). CLI: --translation 0,10,0")]
        public double[]? Translation { get; init; }
    }

    public sealed record TerrainSampleDto(double X, double Z, double? Height, IReadOnlyDictionary<string, int> Attributes);

    public sealed record TerrainSampleResponse(string AssetPath, IReadOnlyList<TerrainSampleDto> Samples, string CookedFile) : IHasSummary
    {
        public string Summary
        {
            get
            {
                var lines = new List<string> { $"{AssetPath}: {Samples.Count} sample(s) (cooked {CookedFile})" };
                foreach (TerrainSampleDto s in Samples)
                {
                    var attrs = new List<string>();
                    foreach (KeyValuePair<string, int> kv in s.Attributes) { attrs.Add($"{kv.Key}={kv.Value}"); }
                    lines.Add($"  ({s.X:0.##}, {s.Z:0.##}) y={(s.Height.HasValue ? s.Height.Value.ToString("0.###", System.Globalization.CultureInfo.InvariantCulture) : "outside")} {string.Join(" ", attrs)}");
                }
                return string.Join(System.Environment.NewLine, lines);
            }
        }
    }

    /// <summary><c>zen terrain.spline road|river|generic --points "x,y,z;x,y,z;..." [--name] [--half-width] [--depth] ...</c> — 開いているレベルに地形スプラインの Entity を作る。</summary>
    [Operation("terrain.spline", Description = "Create a terrain spline entity (Transform + Spline + TerrainSpline) in the open level from world points: a road (flattens), a river (carves + water surface) or a generic band. The terrain updates live (sector diff); save the level and terrain to keep it — ProceduralLandscape.md §13 / River.md",
        Target = OperationTarget.Editor, ReadOnly = false, Affinity = ThreadAffinity.Main, TimeoutSeconds = 60)]
    public sealed record TerrainSplineRequest : IOperationRequest<TerrainSplineResponse>
    {
        [Argument(Description = "road / river / generic")]
        public string Kind { get; init; } = "road";

        [Option("points", Description = "World points [[x, y, z], ...] (2 or more). y is ignored when the spline follows the terrain (default). Default: ±24 m through the terrain center. CLI: --points \"0,0,0;10,0,5\"")]
        public double[][]? Points { get; init; }

        [Option("name", Description = "Entity name (default 'Road N' / 'River N')")]
        public string? Name { get; init; }

        [Option("half-width", Description = "Band half width in meters (default 3)")]
        public double? HalfWidth { get; init; }

        [Option("shoulder", Description = "Shoulder (falloff) width in meters (default 2)")]
        public double? Shoulder { get; init; }

        [Option("depth", Description = "River: depth below the terrain in meters (default 1)")]
        public double? Depth { get; init; }

        [Option("bank-height", Description = "River: bank height above the water in meters (default 0.5)")]
        public double? BankHeight { get; init; }

        [Option("follow-terrain", Description = "Heights follow the terrain (default true). false = the point heights are the target heights")]
        public bool FollowTerrain { get; init; } = true;

        [Option("width-scales", Description = "Per-point width multipliers [1, 1.5, 1] (missing = 1). CLI: --width-scales 1,1.5,1")]
        public double[]? WidthScales { get; init; }

        [Option("material-id", Description = "Surface material id 0..254 painted inside the band (255 = keep)")]
        public int? MaterialId { get; init; }

        [Option("closed", Description = "Close the loop")]
        public bool Closed { get; init; }
    }

    public sealed record TerrainSplineResponse(long EntityId, string Name, string Kind, int PointCount) : IHasSummary
    {
        public string Summary => $"Created {Kind} spline \"{Name}\" (entity {EntityId}, {PointCount} points). The terrain updates live; save the level + terrain to keep it";
    }

    /// <summary><c>zen terrain.volume --center x,y,z --half-size 16,16 [--attribute Density --value 0] [--height] ...</c> — 地形ボリューム(TerrainPatchComponent)の Entity を作る。</summary>
    [Operation("terrain.volume", Description = "Create a terrain volume entity (Transform + TerrainPatch) in the open level: an ellipse or rounded-rect footprint that paints a named attribute (e.g. Density=0 to keep trees out, Ecotope=3), flattens/raises the height and/or sets the surface material. The terrain updates live; save the level + terrain to keep it — ProceduralLandscape.md §13.15",
        Target = OperationTarget.Editor, ReadOnly = false, Affinity = ThreadAffinity.Main, TimeoutSeconds = 60)]
    public sealed record TerrainVolumeRequest : IOperationRequest<TerrainVolumeResponse>
    {
        [Option("center", Description = "World center [x, y, z] (y = target height when --height is set). Default: the terrain center. CLI: --center 10,0,20")]
        public double[]? Center { get; init; }

        [Option("half-size", Description = "Half size [x, z] in meters (default 16,16). CLI: --half-size 16,16")]
        public double[]? HalfSize { get; init; }

        [Option("shape", Description = "ellipse (default) / rect (rounded rectangle)")]
        public string Shape { get; init; } = "ellipse";

        [Option("rotation", Description = "Rotation around Y in degrees (default 0)")]
        public double Rotation { get; init; }

        [Option("falloff", Description = "Edge falloff as a fraction of the half size 0..1 (default 0.25)")]
        public double Falloff { get; init; } = 0.25;

        [Option("corner-radius", Description = "rect: corner radius in meters (default 4)")]
        public double CornerRadius { get; init; } = 4.0;

        [Option("priority", Description = "Apply order among overlapping volumes (higher wins, default 0)")]
        public int Priority { get; init; }

        [Option("attribute", Description = "Named attribute to paint (terrain.attributes). Empty = no paint")]
        public string? Attribute { get; init; }

        [Option("value", Description = "Attribute value 0..1 (default 0)")]
        public double Value { get; init; }

        [Option("biome", Description = "Paint this biome (terrain.biomes name) instead of --attribute/--value: its id into the biome table's storage attribute")]
        public string? Biome { get; init; }

        [Option("paint-blend", Description = "set (default) / add / max / min")]
        public string PaintBlend { get; init; } = "set";

        [Option("height", Description = "Also change the height: flatten to the center y (Alpha). Use --height-blend for add/min/max")]
        public bool Height { get; init; }

        [Option("height-blend", Description = "set (default) / add (--height-offset) / min / max")]
        public string HeightBlend { get; init; } = "set";

        [Option("height-offset", Description = "add: height offset in meters")]
        public double HeightOffset { get; init; }

        [Option("material-id", Description = "Surface material id 0..254 (255 = keep, default)")]
        public int MaterialId { get; init; } = 255;

        [Option("name", Description = "Entity name (default 'Volume N')")]
        public string? Name { get; init; }
    }

    /// <summary><c>zen foliage.layer --mesh /Game/Trees/Pine.znasset [--name] [--align-to-slope 0..1]</c> — ペイント植生の層(FoliagePaintedComponent の Entity)を作って選ぶ。</summary>
    [Operation("foliage.layer", Description = "Create a painted-foliage layer entity (Transform + FoliagePainted with the given static mesh) in the open level and select it, so the foliage brush (Terrain panel) or Ctrl+click in the viewport places instances of that mesh — ProceduralLandscape.md §13.9",
        Target = OperationTarget.Editor, ReadOnly = false, Affinity = ThreadAffinity.Main, TimeoutSeconds = 60)]
    public sealed record FoliageLayerRequest : IOperationRequest<FoliageLayerResponse>
    {
        [Argument(Description = "Static mesh asset path (/Game/...)")]
        public string Mesh { get; init; } = string.Empty;

        [Option("name", Description = "Entity name (default = mesh name)")]
        public string? Name { get; init; }

        [Option("align-to-slope", Description = "0 = upright (default), 1 = follow the terrain normal")]
        public double AlignToSlope { get; init; }

        [Option("cull-distance", Description = "Cull distance in meters (0 = none)")]
        public double CullDistance { get; init; }
    }

    public sealed record FoliageLayerResponse(long EntityId, string Name, string Mesh) : IHasSummary
    {
        public string Summary => $"Created foliage layer \"{Name}\" (entity {EntityId}, mesh {Mesh}) and selected it. Paint with the Terrain panel foliage brush or Ctrl+click on the terrain";
    }

    public sealed record TerrainVolumeResponse(long EntityId, string Name, string Attribute, int PaintSlot) : IHasSummary
    {
        public string Summary => $"Created terrain volume \"{Name}\" (entity {EntityId}{(PaintSlot >= 0 ? $", paints {Attribute} slot {PaintSlot}" : "")}). The terrain updates live; save the level + terrain to keep it";
    }
}
