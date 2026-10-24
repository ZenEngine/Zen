using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Linq;
using ZenEditor.Core;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Serialization;
using ZenEditor.Placement.Heatmap;
using ZenEditor.Placement.Ledger;
using ZenEditor.Placement.Model;
using ZenEditor.Terrain;
using ZenEditor.Primitives;
using ZenEditor.Reflection;

namespace ZenEditor.Placement.Recipe
{
    /// <summary>領域焼きのセクタ矩形(両端を含む)。</summary>
    public readonly record struct PlacementSectorRect(int MinX, int MinZ, int MaxX, int MaxZ)
    {
        public int Width => MaxX - MinX + 1;
        public int Height => MaxZ - MinZ + 1;

        public bool Contains(int sx, int sz) => sx >= MinX && sx <= MaxX && sz >= MinZ && sz <= MaxZ;

        public override string ToString() => string.Create(CultureInfo.InvariantCulture, $"{MinX},{MinZ},{MaxX},{MaxZ}");

        /// <summary>"minX,minZ,maxX,maxZ"(順不同の対角でもよい)。</summary>
        public static bool TryParse(string? text, out PlacementSectorRect rect)
        {
            rect = default;
            if (string.IsNullOrWhiteSpace(text))
            {
                return false;
            }
            string[] parts = text.Split(',', StringSplitOptions.TrimEntries);
            if (parts.Length != 4)
            {
                return false;
            }
            var v = new int[4];
            for (int i = 0; i < 4; i++)
            {
                if (!int.TryParse(parts[i], NumberStyles.Integer, CultureInfo.InvariantCulture, out v[i]))
                {
                    return false;
                }
            }
            rect = new PlacementSectorRect(Math.Min(v[0], v[2]), Math.Min(v[1], v[3]), Math.Max(v[0], v[2]), Math.Max(v[1], v[3]));
            return true;
        }

        /// <summary>
        /// ワールド矩形(m)→ 触れるセクタの矩形(地形原点・セクタ辺長・セクタ数でクランプ)。地形の外なら null。
        /// </summary>
        public static PlacementSectorRect? FromWorld(double x0, double z0, double x1, double z1,
            double originX, double originZ, double sectorMeters, int sectorsX, int sectorsZ)
        {
            if (sectorMeters <= 0 || sectorsX <= 0 || sectorsZ <= 0)
            {
                return null;
            }
            double minX = Math.Min(x0, x1) - originX, maxX = Math.Max(x0, x1) - originX;
            double minZ = Math.Min(z0, z1) - originZ, maxZ = Math.Max(z0, z1) - originZ;
            int sx0 = (int)Math.Floor(minX / sectorMeters);
            int sz0 = (int)Math.Floor(minZ / sectorMeters);
            int sx1 = (int)Math.Ceiling(maxX / sectorMeters) - 1;
            int sz1 = (int)Math.Ceiling(maxZ / sectorMeters) - 1;
            if (sx1 < sx0) sx1 = sx0;
            if (sz1 < sz0) sz1 = sz0;
            if (sx1 < 0 || sz1 < 0 || sx0 >= sectorsX || sz0 >= sectorsZ)
            {
                return null;
            }
            return new PlacementSectorRect(Math.Max(sx0, 0), Math.Max(sz0, 0), Math.Min(sx1, sectorsX - 1), Math.Min(sz1, sectorsZ - 1));
        }
    }

    /// <summary>焼きの入力(CLI <c>bake-placement</c> と エディタの World Partition 地図が共用)。</summary>
    public sealed record PlacementBakeOptions
    {
        /// <summary>レベルの仮想パス。</summary>
        public string LevelPath { get; init; } = string.Empty;
        /// <summary>レイヤーを焼く植生セット(仮想パス、順番どおりに連結)。</summary>
        public IReadOnlyList<string> VegetationSets { get; init; } = Array.Empty<string>();
        /// <summary>地形の仮想パス(null = レベルの最初の TerrainComponent)。</summary>
        public string? Terrain { get; init; }
        /// <summary>出力の仮想パス(null = &lt;level folder&gt;/&lt;LevelName&gt;_Placement.znasset)。</summary>
        public string? Out { get; init; }
        /// <summary>前回結果を無視して全体を焼く(<see cref="Region"/> があれば「領域内を強制で焼く」)。</summary>
        public bool Full { get; init; }
        public int Seed { get; init; } = 1;
        /// <summary>焼きの副作用(占有マスク + 根元パッチ)を地形へ書き戻さない。</summary>
        public bool NoWriteTerrain { get; init; }
        /// <summary>領域焼き(null = 全体)。前回結果が無ければ全体焼きになる。</summary>
        public PlacementSectorRect? Region { get; init; }
    }

    /// <summary>焼きの結果。</summary>
    /// <summary>
    /// 焼き設定の記録(焼き product の隣の <c>&lt;product&gt;.bake.json</c>)。どのバイオームで焼いたかは今まで焼くたびの引数にしか無く、
    /// エディタの自動焼き直し(地形を編集したら焼き直す)が同じ組で焼けなかった。焼くたびに書き、自動焼き直しはこれを読む。
    /// </summary>
    public sealed record PlacementBakeRecord
    {
        public const string Suffix = ".bake.json";
        private static readonly System.Text.Json.JsonSerializerOptions Json = new() { WriteIndented = true };

        /// <summary>焼いた植生セット(仮想パス)。JSON のキーは旧名 "Biomes" のまま(既存の記録を読む)。</summary>
        [System.Text.Json.Serialization.JsonPropertyName("Biomes")]
        public List<string> VegetationSets { get; init; } = new();
        public int Seed { get; init; } = 1;
        /// <summary>地形(仮想パス。null = レベルの最初の TerrainComponent)。</summary>
        public string? Terrain { get; init; }

        public static string PathFor(string productReal) => productReal + Suffix;

        public void Write(string productReal) =>
            File.WriteAllText(PathFor(productReal), System.Text.Json.JsonSerializer.Serialize(this, Json));

        /// <summary>記録を読む(無い / 壊れている = null)。</summary>
        public static PlacementBakeRecord? Load(string productReal)
        {
            try
            {
                string path = PathFor(productReal);
                return File.Exists(path) ? System.Text.Json.JsonSerializer.Deserialize<PlacementBakeRecord>(File.ReadAllText(path)) : null;
            }
            catch (Exception)
            {
                return null;
            }
        }
    }

    /// <summary>
    /// エディタの**ライブ焼き**(保存していない地形の編集を焼いてランタイムへ見せる)の入力。コンテンツは書かない:
    /// 地形 = 呼び側がメモリ上の中身から cook した runtime 地形・出力 = Intermediate の一時 product・副作用(占有 / 根元パッチ)の
    /// 書き戻しなし(保存時の本焼きが行う = §10 の循環を編集中に回さない)。
    /// </summary>
    public sealed record PlacementLiveBakeOptions
    {
        public string LevelPath { get; init; } = string.Empty;
        public IReadOnlyList<string> VegetationSets { get; init; } = Array.Empty<string>();
        public int Seed { get; init; } = 1;
        /// <summary>メモリ上の地形を cook した runtime 地形(実パス)。</summary>
        public string TerrainCookedPath { get; init; } = string.Empty;
        /// <summary>前回の product(実パス。差分焼きの基準 = 直前のライブ焼きか、保存済みの product)。null = 全セクタ。</summary>
        public string? PreviousProductPath { get; init; }
        /// <summary>出力(実パス)。</summary>
        public string OutputPath { get; init; } = string.Empty;
        /// <summary>出力 product の AssetId(= 保存済み product と同じ = ランタイムの参照がそのまま差し替わる)。</summary>
        public AssetId ProductId { get; init; }
    }

    public sealed record PlacementLiveBakeOutcome(string OutputPath, uint BakedSectors, uint Instances, int LayerCount);

    public sealed record PlacementBakeOutcome(string LevelPath, string OutputFile, string TerrainCooked, int LayerCount, uint BakedSectors,
        uint Instances, bool TerrainWritten, int RootPatches, string? BudgetPath, IReadOnlyList<PlacementBudgetOverflow> OverBudget);

    /// <summary>
    /// 焼き込み配置の手順(Docs/Design/ProceduralLandscape.md §6/§8「焼き」)。**ディスク上の保存済み**レベル/バイオーム/地形を読む
    /// (エディタから呼ぶときは先に保存する)。
    /// 手順: レベルを読む → 地形を決める → 地形を runtime 配置へ cook(WorldData の真実)→ バイオームのレイヤー定義をレシピ('PLRC')へ →
    /// 台帳(レベル拡張ブロブ)を 'PLOV' へ → Zen-PlacementBakeHost で焼く(前回出力が同じ場所にあれば差分再焼き、領域焼き)→
    /// 'PLCD' product をコンテンツへ書く → 副作用(占有マスク + 根元パッチ)を地形アセットへ書き戻して再 cook → バジェット地図を書く。
    /// レベル自体は書き換えない(地形 entity の PlacedInstancesComponent が product を参照する)。
    /// 失敗は <see cref="InvalidOperationException"/>(理由付き)。
    /// </summary>
    public sealed class PlacementBakeRunner
    {
        private const string RootPatchLayerName = "Placement Root Patches";

        private readonly IContentMount _mount;
        private readonly IAssetRegistry _registry;
        private readonly IAssetTypeRegistry _types;
        private readonly AssetSerializer _serializer;
        private readonly TypeRegistry? _schema;

        public PlacementBakeRunner(IContentMount mount, IAssetRegistry registry, IAssetTypeRegistry types, AssetSerializer serializer, TypeRegistry? schema)
        {
            _mount = mount;
            _registry = registry;
            _types = types;
            _serializer = serializer;
            _schema = schema;
        }

        /// <summary>レベルの既定の出力パス(&lt;level folder&gt;/&lt;LevelName&gt;_Placement.znasset)。</summary>
        public static string DefaultOutputPath(string levelPath)
        {
            int slash = levelPath.LastIndexOf('/');
            string folder = slash >= 0 ? levelPath[..slash] : string.Empty;
            string name = Path.GetFileNameWithoutExtension(levelPath);
            return $"{folder}/{name}_Placement{AssetFile.Extension}";
        }

        public PlacementBakeOutcome Run(PlacementBakeOptions options, Action<string> info, Action<string> warning)
        {
            if (!NativePlacementBake.IsAvailable(out string? nativeError))
            {
                throw new InvalidOperationException(nativeError);
            }
            if (!_mount.TryResolve(options.LevelPath, out string levelReal) || string.IsNullOrEmpty(levelReal) || !File.Exists(levelReal))
            {
                throw new InvalidOperationException($"Level asset not found: {options.LevelPath}");
            }
            if (_serializer.Read(levelReal) is not EntityAsset level)
            {
                throw new InvalidOperationException($"Not a level asset: {options.LevelPath}");
            }

            // ---- 地形 ----
            string terrainPath = options.Terrain ?? PlacementTerrainCook.FindTerrainPath(level, _schema, _registry)
                ?? throw new InvalidOperationException("No TerrainComponent found in the level; pass --terrain <virtualPath>.");
            if (!_registry.TryGetAsset(terrainPath, out AssetRecord terrainRecord)
                || !_mount.TryResolve(terrainRecord.Path, out string terrainReal) || !File.Exists(terrainReal))
            {
                throw new InvalidOperationException($"Terrain asset not found: {terrainPath}");
            }
            string terrainCooked = PlacementTerrainCook.CookToIntermediate(_types, _registry, _mount, terrainRecord, terrainReal, info);

            // ---- レシピ(バイオームのレイヤー列)+ 台帳(レベル拡張ブロブ)----
            (List<PlacementLayerDefinition> layers, byte[] recipe) = BuildRecipe(options.VegetationSets, info);
            byte[]? ledger = BuildLedger(level, info);

            // ---- 出力(既存があれば AssetId を引き継ぐ = レベルの参照が壊れない。差分再焼きの前回結果にもなる)----
            string outVirtual = options.Out ?? DefaultOutputPath(options.LevelPath);
            if (!_mount.TryResolve(outVirtual, out string outReal) || string.IsNullOrEmpty(outReal))
            {
                throw new InvalidOperationException($"Cannot resolve output path: {outVirtual}");
            }
            AssetId outId = File.Exists(outReal) && AssetFile.TryReadHeader(outReal, out AssetFileHeader existing) ? existing.AssetId : AssetId.New();
            // 領域焼きは前回結果が要る(--full は「領域内を強制」の意味になる)。
            bool usePrevious = File.Exists(outReal) && (!options.Full || options.Region != null);
            string? previous = usePrevious ? outReal : null;
            if (options.Region != null && previous == null)
            {
                warning("region bake needs a previous output; baking every sector instead");
            }
            Directory.CreateDirectory(Path.GetDirectoryName(outReal) ?? ".");

            string tempDir = Path.Combine(EditorPaths.IntermediateDir, "Placement");
            Directory.CreateDirectory(tempDir);
            string recipePath = Path.Combine(tempDir, outId + ".plrc");
            string ledgerPath = Path.Combine(tempDir, outId + ".plov");
            string occupancyPath = Path.Combine(tempDir, outId + ".occupancy");
            string rootPatchesPath = Path.Combine(tempDir, outId + ".rootpatches");
            File.WriteAllBytes(recipePath, recipe);
            if (ledger != null)
            {
                File.WriteAllBytes(ledgerPath, ledger);
            }
            PlacementSectorRect region = options.Region ?? new PlacementSectorRect(0, 0, -1, -1);
            string tempOut = outReal + ".baking";
            int code = NativePlacementBake.ZenBakePlacement(recipePath, terrainCooked, ledger != null ? ledgerPath : null, previous,
                tempOut, occupancyPath, NativePlacementBake.GuidBytes(outId), (uint)options.Seed, options.Full ? 1 : 0,
                out uint bakedSectors, out uint instances, rootPatchesPath, region.MinX, region.MinZ, region.MaxX, region.MaxZ);
            if (code != 0)
            {
                throw new InvalidOperationException("Placement bake failed: " + NativePlacementBake.DescribeCode(code));
            }
            File.Move(tempOut, outReal, overwrite: true);
            // 焼き設定の記録(エディタの自動焼き直しが同じ組で焼く)。
            new PlacementBakeRecord { VegetationSets = options.VegetationSets.ToList(), Seed = options.Seed, Terrain = options.Terrain }.Write(outReal);
            if (options.Region is { } r && previous != null)
            {
                info($"region bake: sectors {r} ({bakedSectors} sectors baked incl. phase-B dependents)");
            }
            info($"occupancy mask: {occupancyPath}");
            info($"root patches: {rootPatchesPath}");
            // 副作用の書き戻し(§6.3 手順 6)= 次の焼きの WorldData 入力。ここでは再焼きしない(循環を切る契約 §10)。
            (bool terrainWritten, int rootPatchCount) = options.NoWriteTerrain
                ? (false, 0)
                : WriteTerrainSideEffects(terrainRecord, terrainReal, occupancyPath, rootPatchesPath, info, warning);
            // バジェット地図(§8): セクタごとの個体数/型数/固定数と予算超過を product の隣の JSON へ。超過は警告する(保存時警告)。
            IReadOnlyList<PlacementBudgetOverflow> overBudget = Array.Empty<PlacementBudgetOverflow>();
            string? budgetPath = null;
            if (PlacementBudgetMap.FromProduct(outReal, layers) is { } budget)
            {
                budgetPath = budget.WriteBeside(outReal);
                overBudget = budget.OverBudget;
                info($"budget map: {budgetPath}");
                foreach (PlacementBudgetOverflow o in overBudget)
                {
                    string layerName = o.Layer >= 0 && o.Layer < layers.Count ? layers[o.Layer].Name : o.Layer.ToString(CultureInfo.InvariantCulture);
                    warning($"over budget: sector ({o.SectorX}, {o.SectorZ}) layer '{layerName}' has {o.Count} instances (max {o.Max}; pinned/essential instances are kept)");
                }
            }
            return new PlacementBakeOutcome(options.LevelPath, outReal, terrainCooked, layers.Count, bakedSectors, instances,
                terrainWritten, rootPatchCount, budgetPath, overBudget);
        }

        /// <summary>
        /// ライブ焼き(<see cref="PlacementLiveBakeOptions"/>)。前回 product があれば差分再焼き(入力が変わったセクタ + 相 B 近傍だけ)。
        /// レベルは台帳(置き換え / 削除 / 固定)を読むためだけに**保存済み**を読む。バイオームも保存済みを読む(編集中のバイオームは保存で効く)。
        /// </summary>
        public PlacementLiveBakeOutcome RunLive(PlacementLiveBakeOptions options, Action<string> info)
        {
            if (!NativePlacementBake.IsAvailable(out string? nativeError))
            {
                throw new InvalidOperationException(nativeError);
            }
            if (!_mount.TryResolve(options.LevelPath, out string levelReal) || string.IsNullOrEmpty(levelReal) || !File.Exists(levelReal)
                || _serializer.Read(levelReal) is not EntityAsset level)
            {
                throw new InvalidOperationException($"Level asset not found: {options.LevelPath}");
            }
            (List<PlacementLayerDefinition> layers, byte[] recipe) = BuildRecipe(options.VegetationSets, info);
            byte[]? ledger = BuildLedger(level, info);
            string tempDir = Path.GetDirectoryName(options.OutputPath) ?? Path.Combine(EditorPaths.IntermediateDir, "PlacementLive");
            Directory.CreateDirectory(tempDir);
            string stem = Path.GetFileNameWithoutExtension(options.OutputPath);
            string recipePath = Path.Combine(tempDir, stem + ".plrc");
            string ledgerPath = Path.Combine(tempDir, stem + ".plov");
            File.WriteAllBytes(recipePath, recipe);
            if (ledger != null)
            {
                File.WriteAllBytes(ledgerPath, ledger);
            }
            string? previous = options.PreviousProductPath != null && File.Exists(options.PreviousProductPath) ? options.PreviousProductPath : null;
            string tempOut = options.OutputPath + ".baking";
            try
            {
                int code = NativePlacementBake.ZenBakePlacement(recipePath, options.TerrainCookedPath, ledger != null ? ledgerPath : null, previous,
                    tempOut, null, NativePlacementBake.GuidBytes(options.ProductId), (uint)options.Seed, previous == null ? 1 : 0,
                    out uint bakedSectors, out uint instances, null, 0, 0, -1, -1);
                if (code != 0)
                {
                    throw new InvalidOperationException("Placement bake failed: " + NativePlacementBake.DescribeCode(code));
                }
                File.Move(tempOut, options.OutputPath, overwrite: true);
                return new PlacementLiveBakeOutcome(options.OutputPath, bakedSectors, instances, layers.Count);
            }
            finally
            {
                TryDelete(recipePath);
                TryDelete(ledgerPath);
                TryDelete(tempOut);
            }
        }

        private (List<PlacementLayerDefinition> Layers, byte[] Recipe) BuildRecipe(IReadOnlyList<string> sets, Action<string> info)
        {
            if (sets.Count == 0)
            {
                throw new InvalidOperationException("--sets <virtualPath[,…]> is required (vegetation sets whose layers are baked).");
            }
            var layers = new List<PlacementLayerDefinition>();
            var biomes = new List<BiomeBinding>();
            for (int b = 0; b < sets.Count; b++)
            {
                string setPath = sets[b];
                if (!_mount.TryResolve(setPath, out string setReal) || !File.Exists(setReal) || _serializer.Read(setReal) is not VegetationSetAsset set)
                {
                    throw new InvalidOperationException($"Vegetation set not found: {setPath}");
                }
                // セットのバイオーム名 → 格納層 + ID(無い名前は例外 = 焼きを止める。黙って「どこでも」にしない)。
                BiomeBinding biome = TerrainBiomes.Current.Resolve(set.Biome, TerrainAttributes.Current);
                layers.AddRange(set.Layers);
                for (int i = 0; i < set.Layers.Count; i++)
                {
                    biomes.Add(biome);
                }
                string where = biome.IsAny ? "anywhere" : $"biome \"{set.Biome}\" (layer {biome.Layer}, id {biome.Id})";
                info($"set[{b}] {setPath}: {set.Layers.Count} layers, {where}");
            }
            if (layers.Count == 0)
            {
                throw new InvalidOperationException("The vegetation sets contain no placement layers.");
            }
            return (layers, PlacementRecipeWriter.Write(layers, ResolveGraph, biomes));
        }

        private static byte[]? BuildLedger(EntityAsset level, Action<string> info)
        {
            DocumentExtensionRecord? ledgerRecord = level.Extensions.FirstOrDefault(e => e.Kind == PlacementOverridesLevelExtension.ExtensionKind);
            if (ledgerRecord != null && PlacementOverridesLevelExtension.Decode(ledgerRecord.Data) is { } decoded && decoded.Entries.Count > 0)
            {
                info($"ledger: {decoded.Entries.Count} entries");
                return PlacementOverridesLevelExtension.ToBinary(decoded.Entries);
            }
            return null;
        }

        private static void TryDelete(string path)
        {
            try
            {
                if (File.Exists(path))
                {
                    File.Delete(path);
                }
            }
            catch (IOException)
            {
            }
            catch (UnauthorizedAccessException)
            {
            }
        }

        /// <summary>
        /// 焼きの副作用を地形アセットへ書き戻す(ProceduralLandscape.md §6.3 手順 6 / §9 L6 rootPatch):
        /// (a) <c>.occupancy</c> raw → <see cref="TerrainAsset.PlacementOccupancy"/>(u8 1 m 格子)、
        /// (b) <c>.rootpatches</c> raw → Kind = Patches の生成層 "Placement Root Patches" + <see cref="TerrainAsset.Patches"/> の
        /// Tag "placement:&lt;layer&gt;" の項目を入れ替え(Additive の円・HeightValue = height・HalfSize = radius・Falloff 0.5)、
        /// (c) 変化があれば同じ AssetId/メタデータで保存し、runtime 配置へ再 cook(次回の bake が新しい WorldData を読む)。
        /// <para>
        /// **契約(§10 循環)**: 配置は「パッチ適用前」の WorldData を読む。書き戻した占有/パッチは地形 → WorldData を変えるので
        /// **次の** bake-placement の入力になる。ここで 2 周目を回してはいけない(収束する保証はない)。同じ結果なら書かない
        /// (バイト比較)ので、入力が変わらない限り「焼く → 書き戻す → 焼く」は 2 回目で安定する。
        /// </para>
        /// </summary>
        private (bool Written, int RootPatches) WriteTerrainSideEffects(AssetRecord terrainRecord, string terrainReal, string occupancyPath,
            string rootPatchesPath, Action<string> info, Action<string> warning)
        {
            if (!AssetFile.TryReadHeader(terrainReal, out AssetFileHeader terrainHeader) || _serializer.Read(terrainReal) is not TerrainAsset terrain)
            {
                warning($"terrain write-back skipped: cannot read {terrainRecord.Path} as a Terrain asset");
                return (false, 0);
            }
            bool changed = false;

            // (a) 占有マスク
            if (File.Exists(occupancyPath))
            {
                byte[] occupancy = PlacementBakeSideEffects.ParseOccupancy(File.ReadAllBytes(occupancyPath), out uint ow, out uint oh);
                if (!PlacementBakeSideEffects.OccupancyFitsTerrain(ow, oh, terrain.SourceWidth, terrain.SourceHeight))
                {
                    warning($"terrain write-back: occupancy {ow}x{oh} does not fit the terrain source {terrain.SourceWidth}x{terrain.SourceHeight}; skipped");
                }
                else if (terrain.PlacementOccupancy == null || !terrain.PlacementOccupancy.Load().AsSpan().SequenceEqual(occupancy))
                {
                    terrain.PlacementOccupancy = new AssetBulkData(occupancy);
                    changed = true;
                }
            }

            // (b) 根元パッチ(自分のタグの分だけ入れ替える。手置きのパッチは触らない)
            int rootPatchCount = 0;
            if (File.Exists(rootPatchesPath))
            {
                List<PlacementRootPatch> rootPatches = PlacementBakeSideEffects.ParseRootPatches(File.ReadAllBytes(rootPatchesPath));
                rootPatchCount = rootPatches.Count;
                List<TerrainPatch> fresh = rootPatches.Select(ToTerrainPatch).ToList();
                List<TerrainPatch> old = terrain.Patches.Where(p => p.IsPlacementGenerated).ToList();
                if (!SamePatches(old, fresh))
                {
                    terrain.Patches.RemoveAll(p => p.IsPlacementGenerated);
                    terrain.Patches.AddRange(fresh);
                    changed = true;
                }
                if (fresh.Count > 0 && !terrain.EditLayers.Any(l => l.Kind == TerrainEditLayerKind.Patches && l.Name == RootPatchLayerName))
                {
                    terrain.AddGeneratedLayer(TerrainEditLayerKind.Patches, RootPatchLayerName);
                    changed = true;
                }
            }

            if (!changed)
            {
                info("terrain write-back: no change (occupancy/root patches identical)");
                return (false, rootPatchCount);
            }
            // (c) 保存 + 再 cook(同じ AssetId/エディタメタデータ = 参照が壊れない)
            File.WriteAllBytes(terrainReal, _serializer.Write(terrain, terrainHeader.AssetId, terrainHeader.EditorMetadata));
            PlacementTerrainCook.CookToIntermediate(_types, _registry, _mount, terrainRecord, terrainReal, info);
            info($"terrain write-back: {terrainRecord.Path} updated (occupancy + {rootPatchCount} root patches); the next bake reads the new WorldData");
            return (true, rootPatchCount);
        }

        private static TerrainPatch ToTerrainPatch(PlacementRootPatch p) => new()
        {
            Shape = TerrainPatchShape.Circle,
            CenterX = p.X,
            CenterZ = p.Z,
            HalfSizeX = p.Radius,
            HalfSizeZ = p.Radius,
            Falloff = 0.5f,
            Blend = TerrainPatchBlend.Additive,
            HeightValue = p.Height,
            Tag = TerrainPatch.PlacementTagPrefix + p.LayerIndex.ToString(CultureInfo.InvariantCulture),
        };

        private static bool SamePatches(List<TerrainPatch> a, List<TerrainPatch> b)
        {
            if (a.Count != b.Count)
            {
                return false;
            }
            for (int i = 0; i < a.Count; i++)
            {
                TerrainPatch x = a[i], y = b[i];
                if (x.Shape != y.Shape || x.CenterX != y.CenterX || x.CenterZ != y.CenterZ || x.HalfSizeX != y.HalfSizeX || x.HalfSizeZ != y.HalfSizeZ
                    || x.Falloff != y.Falloff || x.Blend != y.Blend || x.HeightValue != y.HeightValue || x.Tag != y.Tag || x.Priority != y.Priority)
                {
                    return false;
                }
            }
            return true;
        }

        private PlacementGraphAsset? ResolveGraph(AssetId id)
        {
            if (!_registry.TryGetAsset(id, out AssetRecord record) || !_mount.TryResolve(record.Path, out string real) || !File.Exists(real))
            {
                return null;
            }
            return _serializer.Read(real) as PlacementGraphAsset;
        }
    }
}
