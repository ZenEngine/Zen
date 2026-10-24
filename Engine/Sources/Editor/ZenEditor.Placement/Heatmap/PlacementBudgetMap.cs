using System;
using System.Collections.Generic;
using System.IO;
using System.Text.Json;
using System.Text.Json.Serialization;
using ZenEditor.Placement.Model;
using ZenEditor.Placement.Recipe;

namespace ZenEditor.Placement.Heatmap
{
    /// <summary>予算超過 1 件(セクタ・レイヤー・個体数・上限)。</summary>
    public sealed record PlacementBudgetOverflow(
        [property: JsonPropertyName("sx")] int SectorX,
        [property: JsonPropertyName("sz")] int SectorZ,
        [property: JsonPropertyName("layer")] int Layer,
        [property: JsonPropertyName("count")] uint Count,
        [property: JsonPropertyName("max")] int Max);

    /// <summary>
    /// バジェット地図(ProceduralLandscape.md §8「バジェット」)= 焼き product のセクタごとの個体数・型数・固定個体数・essential 数と、
    /// レイヤー予算の超過。焼き(<see cref="PlacementBakeRunner"/>)が product の隣に <c>&lt;output&gt;.budget.json</c> として書き、
    /// World Partition の真上地図がセクタを着色して重ねる。三角形数は未対応(メッシュ asset に三角形数の要約が無い)。
    /// </summary>
    public sealed class PlacementBudgetMap
    {
        public const string Suffix = ".budget.json";

        [JsonPropertyName("sectorsX")] public int SectorsX { get; set; }
        [JsonPropertyName("sectorsZ")] public int SectorsZ { get; set; }
        /// <summary>個体数。index = sz × sectorsX + sx。</summary>
        [JsonPropertyName("counts")] public uint[] Counts { get; set; } = Array.Empty<uint>();
        /// <summary>現れる型の数(統計が読めなかった旧経路では空)。</summary>
        [JsonPropertyName("types")] public uint[] TypeCounts { get; set; } = Array.Empty<uint>();
        /// <summary>台帳の固定個体(Move/Pin)の数。</summary>
        [JsonPropertyName("pinned")] public uint[] Pinned { get; set; } = Array.Empty<uint>();
        [JsonPropertyName("essential")] public uint[] Essential { get; set; } = Array.Empty<uint>();
        [JsonPropertyName("overBudget")] public List<PlacementBudgetOverflow> OverBudget { get; set; } = new();
        /// <summary>地形原点(セクタ (0,0) の (−x, −z) 角)。</summary>
        [JsonPropertyName("originX")] public float OriginX { get; set; }
        [JsonPropertyName("originZ")] public float OriginZ { get; set; }
        [JsonPropertyName("sectorMeters")] public float SectorMeters { get; set; } = 128.0f;

        public uint Count(int sx, int sz) => At(Counts, sx, sz);
        public uint TypeCount(int sx, int sz) => At(TypeCounts, sx, sz);
        public uint PinnedCount(int sx, int sz) => At(Pinned, sx, sz);

        public bool IsOverBudget(int sx, int sz)
        {
            foreach (PlacementBudgetOverflow o in OverBudget)
            {
                if (o.SectorX == sx && o.SectorZ == sz) return true;
            }
            return false;
        }

        public uint Max()
        {
            uint max = 0;
            foreach (uint c in Counts) max = Math.Max(max, c);
            return max;
        }

        private uint At(uint[] values, int sx, int sz)
        {
            if (sx < 0 || sz < 0 || sx >= SectorsX || sz >= SectorsZ) return 0;
            int index = sz * SectorsX + sx;
            return index < values.Length ? values[index] : 0;
        }

        public static string PathFor(string productPath) => productPath + Suffix;

        /// <summary>統計からバジェット地図を組む(layers = 焼いたレイヤー列。null なら予算超過は判定しない)。</summary>
        public static PlacementBudgetMap FromStats(PlacementSectorStats stats, IReadOnlyList<PlacementLayerDefinition>? layers)
        {
            int sectors = stats.SectorsX * stats.SectorsZ;
            var types = new uint[sectors];
            for (int s = 0; s < sectors; s++)
            {
                types[s] = (uint)stats.TypeCount(s);
            }
            var map = new PlacementBudgetMap
            {
                SectorsX = stats.SectorsX,
                SectorsZ = stats.SectorsZ,
                Counts = stats.Counts,
                TypeCounts = types,
                Pinned = stats.Pinned,
                Essential = stats.Essential,
                OriginX = stats.OriginX,
                OriginZ = stats.OriginZ,
                SectorMeters = stats.SectorMeters,
            };
            if (layers != null)
            {
                foreach ((int sx, int sz, int layer, uint count, int max) in stats.OverBudget(layers))
                {
                    map.OverBudget.Add(new PlacementBudgetOverflow(sx, sz, layer, count, max));
                }
            }
            return map;
        }

        /// <summary>焼き product を読んでバジェット地図を組む(native の統計 → 無ければ個体数だけ)。失敗は null。</summary>
        public static PlacementBudgetMap? FromProduct(string productPath, IReadOnlyList<PlacementLayerDefinition>? layers = null)
        {
            if (PlacementSectorStats.FromProduct(productPath) is { } stats)
            {
                return FromStats(stats, layers);
            }
            if (!NativePlacementBake.IsAvailable(out _))
            {
                return null;
            }
            if (NativePlacementBake.ZenReadPlacementSectorCounts(productPath, out uint sx, out uint sz, null, 0, null) != 0)
            {
                return null;
            }
            var counts = new uint[sx * sz];
            var origin = new float[3];
            if (NativePlacementBake.ZenReadPlacementSectorCounts(productPath, out sx, out sz, counts, (uint)counts.Length, origin) != 0)
            {
                return null;
            }
            return new PlacementBudgetMap { SectorsX = (int)sx, SectorsZ = (int)sz, Counts = counts, OriginX = origin[0], OriginZ = origin[2] };
        }

        /// <summary>product の隣へ JSON を書き、そのパスを返す。</summary>
        public string WriteBeside(string productPath)
        {
            string path = PathFor(productPath);
            File.WriteAllText(path, ToJson());
            return path;
        }

        /// <summary>product の隣へ JSON を書く。書けたら JSON のパス、product が読めなければ null。</summary>
        public static string? WriteBesideProduct(string productPath, IReadOnlyList<PlacementLayerDefinition>? layers = null)
            => FromProduct(productPath, layers)?.WriteBeside(productPath);

        public string ToJson() => JsonSerializer.Serialize(this, Options);

        public static PlacementBudgetMap? FromJson(string json)
        {
            try
            {
                return JsonSerializer.Deserialize<PlacementBudgetMap>(json, Options);
            }
            catch (JsonException)
            {
                return null;
            }
        }

        public static PlacementBudgetMap? Load(string jsonPath) => File.Exists(jsonPath) ? FromJson(File.ReadAllText(jsonPath)) : null;

        private static readonly JsonSerializerOptions Options = new() { WriteIndented = false };
    }
}
