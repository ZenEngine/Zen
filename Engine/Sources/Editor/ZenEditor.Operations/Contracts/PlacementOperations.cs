namespace ZenEditor.Operations.Contracts
{
    /// <summary>
    /// <c>zen bake-placement &lt;levelPath&gt; --sets &lt;set.znasset[,…]&gt; [--terrain &lt;terrain.znasset&gt;] [--out &lt;path&gt;] [--full] [--seed N]</c> —
    /// 焼き込み配置(Docs/Design/ProceduralLandscape.md §6)。レベルの地形(cooked WorldData)+ 植生セットのレイヤー定義(生えるバイオーム = プロジェクトのバイオーム表)+ レベルの台帳から
    /// 'PLCD' product を焼く。差分再焼き(前回の出力が同じ場所にあれば dirty セクタ + 依存だけ)。<c>--full</c> で全体再焼き。
    /// 出力はレベルと同じフォルダの <c>&lt;LevelName&gt;_Placement.znasset</c>(既定)。地形 entity に PlacedInstancesComponent を付けて参照する。
    /// </summary>
    [Operation("bake-placement", Description = "Bake procedural placement (PlacedInstanceStream) for a level from its terrain and vegetation-set layer definitions",
        Target = OperationTarget.Headless, TimeoutSeconds = 1800, RunsInCallerProcess = true)]
    public sealed record BakePlacementRequest : IOperationRequest<BakePlacementResponse>
    {
        [Argument(Description = "Virtual path of the level asset")]
        public string LevelPath { get; init; } = string.Empty;

        [Option("sets", Description = "Comma separated virtual paths of vegetation sets whose layers are baked (in order). Each set grows only in its biome (project biome table)")]
        public string? VegetationSets { get; init; }

        [Option("terrain", Description = "Virtual path of the Terrain asset (default: the first TerrainComponent in the level)")]
        public string? Terrain { get; init; }

        [Option("out", Description = "Virtual path of the output product asset (default: <level folder>/<LevelName>_Placement.znasset)")]
        public string? Out { get; init; }

        [Option("full", Description = "Ignore the previous output and bake every sector")]
        public bool Full { get; init; }

        [Option("seed", Description = "Bake seed (default 1)")]
        public int? Seed { get; init; }

        [Option("no-write-terrain", Description = "Do not write the bake side effects (PlacementOccupancy bulk + 'Placement Root Patches' layer) back into the Terrain asset")]
        public bool NoWriteTerrain { get; init; }

        [Option("region", Description = "Region bake: sector rectangle [minX, minZ, maxX, maxZ] (inclusive; CLI: --region 0,0,3,3). Only dirty sectors inside it (all of them with --full) plus their phase-B dependents are baked; dirty sectors outside stay for the next bake. Needs a previous output")]
        public int[]? Region { get; init; }
    }

    public sealed record BakePlacementResponse(string LevelPath, string OutputFile, string TerrainCooked, int LayerCount, uint BakedSectors, uint Instances,
        bool TerrainWritten = false, int RootPatches = 0) : IHasSummary
    {
        public string Summary => $"Baked placement for {LevelPath}: {Instances} instances, {BakedSectors} sectors baked, {LayerCount} layers -> {OutputFile}"
            + (TerrainWritten ? $" (terrain updated: occupancy + {RootPatches} root patches)" : string.Empty);
    }
}

namespace ZenEditor.Operations.Contracts
{
    /// <summary>
    /// <c>zen placement.override &lt;levelPath&gt; --op delete|move|pin (--id &lt;candidateId&gt; | --near &lt;x,y,z&gt;) [--to &lt;x,y,z&gt;] [--scale S] [--yaw deg] [--product &lt;path&gt;]</c>
    /// / <c>--list</c> / <c>--clear &lt;candidateId&gt;</c> — 焼き込み配置のオーバーライド台帳(ProceduralLandscape.md §6.5)をレベルの
    /// 拡張ブロブ(Kind "placementoverrides"、JSON)に追記/更新/削除する。個体は焼き結果 product(既定 = レベル隣の
    /// <c>&lt;LevelName&gt;_Placement.znasset</c>)から候補 ID か最近傍(ワールド m)で引く。Move/Pin は実体(レイヤー・種・TRS・seed)を
    /// 丸ごと台帳に持つ = 元候補が消えても復元可。台帳は次の <c>bake-placement</c> が事前登録として読む(Place の後に当てない)。
    /// 位置はワールド m で受け、台帳には地形原点基準 m(product の origin を引いた値)で入る。
    /// </summary>
    [Operation("placement.override", Description = "Add/update/list/clear entries of a level's placement override ledger (Delete/Move/Pin) — Docs/Design/ProceduralLandscape.md §6.5",
        // 台帳はレベルの拡張。エディタで開いているレベルの文書は拡張を自前の編集モデルで持つので、開いている実体へは当てられない
        // = ファイルへ書く(呼び出しプロセス)。エディタがそのレベルを保存すると上書きされる(Operations.md §3.1 の注意が診断に出る)。
        Target = OperationTarget.Headless, TimeoutSeconds = 120, RunsInCallerProcess = true)]
    public sealed record PlacementOverrideRequest : IOperationRequest<PlacementOverrideResponse>
    {
        [Argument(Description = "Virtual path of the level asset (owner of the ledger)")]
        public string LevelPath { get; init; } = string.Empty;

        [Option("op", Description = "delete | move | pin")]
        public string? Op { get; init; }

        [Option("id", Description = "Candidate id (decimal u64) of the baked instance")]
        public string? Id { get; init; }

        [Option("near", Description = "World position [x, y, z] (metres): pick the nearest baked instance. CLI: --near 10,0,20")]
        public double[]? Near { get; init; }

        [Option("to", Description = "move/pin: target world position [x, y, z] (metres). Default: the instance's baked position. CLI: --to 10,0,20")]
        public double[]? To { get; init; }

        [Option("scale", Description = "move/pin: uniform scale (default: the instance's baked scale)")]
        public double? Scale { get; init; }

        [Option("yaw", Description = "move/pin: yaw in degrees around +Y (default: keep the instance's baked rotation)")]
        public double? Yaw { get; init; }

        [Option("rotation", Description = "move/pin: raw packed rotation (smallest-three u32). Overrides --yaw")]
        public long? Rotation { get; init; }

        [Option("product", Description = "Virtual path of the placement product (default: <level folder>/<LevelName>_Placement.znasset)")]
        public string? Product { get; init; }

        [Option("list", Description = "Print the ledger entries and exit")]
        public bool List { get; init; }

        [Option("clear", Description = "Remove the entry with this candidate id ('all' removes every entry)")]
        public string? Clear { get; init; }
    }

    /// <summary>台帳の 1 項目(表示用。candidateId は 10 進文字列)。</summary>
    public sealed record PlacementOverrideEntryDto(string CandidateId, string Op, uint LayerIndex, uint SpeciesIndex, int SectorX, int SectorZ,
        float X, float Y, float Z, float Scale, uint Rotation, ushort Seed);

    public sealed record PlacementOverrideResponse(string LevelPath, string Action, int EntryCount, PlacementOverrideEntryDto? Entry,
        System.Collections.Generic.IReadOnlyList<PlacementOverrideEntryDto> Entries) : IHasSummary
    {
        public string Summary
        {
            get
            {
                if (Action == "list")
                {
                    var sb = new System.Text.StringBuilder();
                    sb.Append($"{LevelPath}: {EntryCount} ledger entries");
                    foreach (PlacementOverrideEntryDto e in Entries)
                    {
                        sb.Append('\n').Append(Format(e));
                    }
                    return sb.ToString();
                }
                return Entry != null
                    ? $"{Action} {LevelPath}: {Format(Entry)} ({EntryCount} entries)"
                    : $"{Action} {LevelPath}: {EntryCount} entries";
            }
        }

        private static string Format(PlacementOverrideEntryDto e) =>
            $"  {e.Op,-6} id={e.CandidateId} layer={e.LayerIndex} species={e.SpeciesIndex} sector=({e.SectorX},{e.SectorZ}) " +
            $"pos=({e.X:0.###},{e.Y:0.###},{e.Z:0.###}) scale={e.Scale:0.###} rot=0x{e.Rotation:X8} seed={e.Seed}";
    }

    /// <summary>
    /// <c>zen placement.heatmap &lt;levelPath&gt; --set &lt;set.znasset&gt; --layer &lt;index&gt; [--terrain &lt;terrain.znasset&gt;] [--texels-per-sector N] --out &lt;png&gt;</c> —
    /// 植生セットの 1 レイヤーの viability を、レベルの地形(cooked WorldData)上で粗い格子(既定 1 セクタ = 32 テクセル = 4 m)に評価し
    /// PNG(固定カラーランプ)に書く(§8「バイオームエディタ」のヒートマップ)。評価は焼きと同じ PlacementCook の決定実装。
    /// 隣に <c>&lt;out&gt;.raw</c>(u32 w, u32 h, u16[w×h])も残す。
    /// </summary>
    [Operation("placement.heatmap", Description = "Evaluate a vegetation-set layer's viability over the level terrain and write a heat-map PNG",
        Target = OperationTarget.Headless, TimeoutSeconds = 600, WritesAssets = false)]
    public sealed record PlacementHeatmapRequest : IOperationRequest<PlacementHeatmapResponse>
    {
        [Argument(Description = "Virtual path of the level asset")]
        public string LevelPath { get; init; } = string.Empty;

        [Option("set", Description = "Virtual path of the vegetation set")]
        public string? VegetationSet { get; init; }

        [Option("layer", Description = "Layer index inside the vegetation set (default 0)")]
        public int Layer { get; init; }

        [Option("terrain", Description = "Virtual path of the Terrain asset (default: the first TerrainComponent in the level)")]
        public string? Terrain { get; init; }

        [Option("texels-per-sector", Description = "Texels per 128 m sector (default 32 = 4 m)")]
        public int? TexelsPerSector { get; init; }

        [Option("out", Description = "Output PNG file path (real path)")]
        public string? Out { get; init; }
    }

    public sealed record PlacementHeatmapResponse(string LevelPath, string VegetationSet, int Layer, string OutputPng, string OutputRaw,
        int Width, int Height, float OriginX, float OriginZ, int SectorsX, int SectorsZ) : IHasSummary
    {
        public string Summary => $"Viability heat map for {VegetationSet}[{Layer}] on {LevelPath}: {Width}x{Height} -> {OutputPng}";
    }
}
