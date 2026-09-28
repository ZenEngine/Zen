using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Threading;
using System.Threading.Tasks;
using ZenEditor.Core;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Serialization;
using ZenEditor.Core.Services;
using ZenEditor.Placement.Heatmap;
using ZenEditor.Placement.Model;
using ZenEditor.Placement.Recipe;
using ZenEditor.Reflection;
using ZenEditor.WorldPartition.Model;
using ZenEditor.WorldPartition.Scene;

namespace ZenEditor.PlacementEditor.Integration
{
    /// <summary>
    /// World Partition 地図の手続き配置ツールの実装(ProceduralLandscape.md §8)。
    /// - ヒートマップ = <see cref="PlacementHeatmapRunner"/>(焼きホストの CPU 決定実装。GPU 版 Viability.slang とビット一致 =
    ///   RendererTests PlacementViabilityGpuTest で固定済みなので、エディタは IPC なしで同じ値を得る)。
    /// - バジェット地図 = 焼き product の隣の <c>.budget.json</c>(焼いた時の予算超過込み)→ 無ければ product を直接読む。
    /// - 焼き = <see cref="PlacementBakeRunner"/>(CLI の bake-placement と同じ手順。保存済みのアセットを読む)。
    /// 重い処理はスレッドプールで回し、結果だけを返す。
    /// </summary>
    public sealed class PlacementMapSource : IPlacementMapSource
    {
        private readonly IContentMount _mount;
        private readonly IAssetRegistry _registry;
        private readonly IAssetTypeRegistry _types;
        private readonly AssetSerializer _serializer;
        private readonly IAssetManager _assets;
        private readonly ILogService _log;
        private readonly IServiceProvider _services;

        public PlacementMapSource(IContentMount mount, IAssetRegistry registry, IAssetTypeRegistry types, AssetSerializer serializer,
            IAssetManager assets, ILogService log, IServiceProvider services)
        {
            _mount = mount;
            _registry = registry;
            _types = types;
            _serializer = serializer;
            _assets = assets;
            _log = log;
            _services = services;
        }

        private TypeRegistry? Schema => _services.GetService(typeof(TypeRegistry)) as TypeRegistry;

        public IReadOnlyList<MapVegetationSetChoice> ListVegetationSets()
        {
            var choices = new List<MapVegetationSetChoice>();
            foreach (AssetRecord record in _registry.Enumerate())
            {
                if (!_types.TryGetTypeByWireId(record.TypeId, out Type? type) || type != typeof(VegetationSetAsset))
                {
                    continue;
                }
                IReadOnlyList<string> layers = Array.Empty<string>();
                if (_mount.TryResolve(record.Path, out string real) && File.Exists(real) && _serializer.Read(real) is VegetationSetAsset biome)
                {
                    layers = biome.Layers.Select((l, i) => $"{i}: {l.Name} ({l.Tier})").ToList();
                }
                choices.Add(new MapVegetationSetChoice(record.AssetId, record.Path, layers));
            }
            choices.Sort((a, b) => string.CompareOrdinal(a.Path, b.Path));
            return choices;
        }

        public async Task<MapImageOverlay> BuildHeatmapAsync(AssetId levelId, AssetId biomeId, int layerIndex, CancellationToken cancellation)
        {
            // 編集中のバイオーム(未保存の変更も見る)。
            AssetHandle<VegetationSetAsset> handle = await _assets.LoadAssetAsync<VegetationSetAsset>(biomeId, cancellation);
            cancellation.ThrowIfCancellationRequested();
            VegetationSetAsset biome = _assets.Get(handle);
            if (layerIndex < 0 || layerIndex >= biome.Layers.Count)
            {
                throw new InvalidOperationException($"Layer {layerIndex} is out of range (the vegetation set has {biome.Layers.Count} layers).");
            }
            string layerName = biome.Layers[layerIndex].Name;
            string title = $"{Path.GetFileNameWithoutExtension(PathOf(biomeId))} / {layerName}";
            // UI が持つアセットをスレッドプールから読まない: ここ(UI スレッド)で直列化したスナップショットを渡し、プール側で複製に戻す。
            var tagged = new FieldTaggedSerializer();
            byte[] biomeSnapshot = tagged.SerializeRuntime(biome);
            return await Task.Run(() =>
            {
                var biomeCopy = (VegetationSetAsset)tagged.DeserializeRuntime(biomeSnapshot, typeof(VegetationSetAsset));
                string terrainCooked = CookLevelTerrain(levelId);
                cancellation.ThrowIfCancellationRequested();
                PlacementHeatmapResult result = PlacementHeatmapRunner.Run(biomeCopy, layerIndex, terrainCooked, PlacementHeatmap.DefaultTexelsPerSector,
                    ResolveGraph, pngPath: null);
                byte[] rgba = PlacementHeatmap.ToRgba(result.Values, result.Width, result.Height, alpha: 170);
                double sectorMeters = result.SectorsX > 0 ? result.MetersPerTexel * result.Width / result.SectorsX : 128.0;
                return new MapImageOverlay(title, result.Width, result.Height, rgba, result.OriginX, result.OriginZ,
                    result.OriginX + result.SectorsX * sectorMeters, result.OriginZ + result.SectorsZ * sectorMeters);
            }, cancellation);
        }

        public Task<MapSectorOverlay?> LoadBudgetAsync(AssetId levelId, CancellationToken cancellation)
        {
            return Task.Run(() =>
            {
                string? product = ProductPath(levelId);
                if (product == null || !File.Exists(product))
                {
                    return null;
                }
                PlacementBudgetMap? budget = PlacementBudgetMap.Load(PlacementBudgetMap.PathFor(product))
                    ?? PlacementBudgetMap.FromProduct(product);
                return budget != null ? ToOverlay(budget) : null;
            }, cancellation);
        }

        public async Task<PlacementMapBakeResult> BakeAsync(AssetId levelId, IReadOnlyList<AssetId> biomeIds, (double X0, double Z0, double X1, double Z1)? worldRegion,
            bool force, CancellationToken cancellation, bool allowUnsavedLevel = false)
        {
            string levelPath = PathOf(levelId);
            var biomePaths = biomeIds.Select(PathOf).ToList();

            // ---- 未保存の入力は焼かない(焼きはディスク上の保存済みアセットを読み、地形アセットへ書き戻す)----
            if (!allowUnsavedLevel && _assets.IsDirty(levelId))
            {
                return Refused($"the level {levelPath} has unsaved changes. Save it first (the bake reads saved assets).");
            }
            for (int i = 0; i < biomeIds.Count; i++)
            {
                if (_assets.IsDirty(biomeIds[i]))
                {
                    return Refused($"the vegetation set {biomePaths[i]} has unsaved changes. Save it first (the bake reads saved assets).");
                }
            }
            (bool terrainFound, AssetRecord terrainRecord) = await Task.Run(() => FindSavedLevelTerrain(levelId), cancellation);
            cancellation.ThrowIfCancellationRequested();
            AssetId terrainId = terrainFound ? terrainRecord.AssetId : default;
            if (terrainId.IsValid && _assets.IsDirty(terrainId))
            {
                return Refused($"the terrain {terrainRecord.Path} has unsaved changes. Save it first (the bake writes placement results back into the terrain asset).");
            }
            // 編集中にロード済みの地形は、外からファイルを書き換える前に遅延 bulk を全部読み込んでおく
            // (書き換え後に古いオフセットで新しいファイルを読むと壊れた値になる)。
            bool noWriteTerrain = false;
            if (terrainId.IsValid && _assets.TryGetUntyped(new AssetHandle(terrainId), out Asset terrainInstance))
            {
                try
                {
                    foreach ((string _, AssetBulkData bulk) in AssetBulkMap.Collect(terrainInstance))
                    {
                        bulk?.Load();
                    }
                }
                catch (Exception e)
                {
                    // 読み込めないなら書き戻さない(ロード済みインスタンスを壊さない)。
                    noWriteTerrain = true;
                    _log.Log(LogLevel.Warning, $"terrain {terrainRecord.Path} is open in the editor and its bulk data could not be loaded ({e.Message}); "
                        + "placement side effects (occupancy / root patches) will not be written to the terrain", "Placement");
                }
            }
            cancellation.ThrowIfCancellationRequested();

            // 焼き本体は始まったら止まらない。呼び出し側はこのタスクの完了まで次の焼きを始めないこと。
            (PlacementMapBakeResult result, bool terrainWritten) = await Task.Run(() =>
            {
                var messages = new List<(bool Warning, string Text)>();
                try
                {
                    PlacementSectorRect? region = null;
                    if (worldRegion is { } w)
                    {
                        string? product = ProductPath(levelId);
                        PlacementSectorStats? stats = product != null ? PlacementSectorStats.FromProduct(product) : null;
                        if (stats == null)
                        {
                            messages.Add((true, "region bake needs a previous bake of this level; baking the whole level"));
                        }
                        else
                        {
                            region = PlacementSectorRect.FromWorld(w.X0, w.Z0, w.X1, w.Z1, stats.OriginX, stats.OriginZ, stats.SectorMeters,
                                stats.SectorsX, stats.SectorsZ)
                                ?? throw new InvalidOperationException("The selected cells are outside the terrain.");
                        }
                    }
                    var runner = new PlacementBakeRunner(_mount, _registry, _types, _serializer, Schema);
                    PlacementBakeOutcome outcome = runner.Run(new PlacementBakeOptions
                    {
                        LevelPath = levelPath,
                        VegetationSets = biomePaths,
                        Full = force,
                        Region = region,
                        NoWriteTerrain = noWriteTerrain,
                    }, text => messages.Add((false, text)), text => messages.Add((true, text)));
                    PlacementBudgetMap? budget = outcome.BudgetPath != null ? PlacementBudgetMap.Load(outcome.BudgetPath) : null;
                    string scope = region is { } r ? $"sectors {r}" : "whole level";
                    string message = $"Baked {scope}: {outcome.BakedSectors} sectors re-solved, {outcome.Instances} instances"
                        + (outcome.OverBudget.Count > 0 ? $", {outcome.OverBudget.Count} over budget" : string.Empty)
                        + (noWriteTerrain ? " (terrain side effects were not written)" : string.Empty) + ".";
                    return (new PlacementMapBakeResult(true, message, budget != null ? ToOverlay(budget) : null), outcome.TerrainWritten);
                }
                catch (InvalidOperationException e)
                {
                    messages.Add((true, e.Message));
                    return (new PlacementMapBakeResult(false, "Bake failed: " + e.Message, null), false);
                }
                finally
                {
                    foreach ((bool warning, string text) in messages)
                    {
                        _log.Log(warning ? LogLevel.Warning : LogLevel.Info, text, "Placement");
                    }
                }
            }, cancellation);

            // 地形ファイルが書き換わったら、ロード済みのインスタンスをディスクの内容へ差し替える
            // (キャンセルされていても行う = ディスクはもう変わっている)。
            if (terrainWritten && terrainId.IsValid && _assets.TryGetUntyped(new AssetHandle(terrainId), out Asset _))
            {
                if (_assets.IsDirty(terrainId))
                {
                    _log.Log(LogLevel.Warning, $"terrain {terrainRecord.Path} was edited during the bake; the editor keeps your edits, "
                        + "but saving them overwrites the placement side effects written by the bake (bake again after saving)", "Placement");
                }
                else if (_mount.TryResolve(terrainRecord.Path, out string terrainReal) && File.Exists(terrainReal))
                {
                    try
                    {
                        // UI スレッドで読む(プロパティ部だけ・bulk は遅延)= dirty 判定との間に編集が割り込まない。
                        _assets.NotifyExternalOverwrite(terrainId, _serializer.Read(terrainReal));
                    }
                    catch (Exception e)
                    {
                        _log.Log(LogLevel.Warning, $"terrain {terrainRecord.Path} was rewritten by the bake but could not be reloaded: {e.Message}", "Placement");
                    }
                }
            }
            return result;
        }

        private PlacementMapBakeResult Refused(string reason)
        {
            _log.Log(LogLevel.Warning, "Bake refused: " + reason, "Placement");
            return new PlacementMapBakeResult(false, "Bake refused: " + reason, null);
        }

        /// <summary>保存済みレベルが参照する地形のレコード(見つからなければ Found=false。理由は焼き本体が報告する)。</summary>
        private (bool Found, AssetRecord Record) FindSavedLevelTerrain(AssetId levelId)
        {
            try
            {
                if (!_registry.TryGetAsset(levelId, out AssetRecord levelRecord) || !_mount.TryResolve(levelRecord.Path, out string levelReal)
                    || !File.Exists(levelReal) || _serializer.Read(levelReal) is not EntityAsset level)
                {
                    return (false, default);
                }
                string? terrainPath = PlacementTerrainCook.FindTerrainPath(level, Schema, _registry);
                return terrainPath != null && _registry.TryGetAsset(terrainPath, out AssetRecord terrainRecord) ? (true, terrainRecord) : (false, default);
            }
            catch (Exception)
            {
                return (false, default);
            }
        }

        /// <summary>バジェット地図 → セクタオーバーレイ(ラベル = 個体数 / 型数 / 固定数)。</summary>
        internal static MapSectorOverlay ToOverlay(PlacementBudgetMap budget)
        {
            int sectors = budget.SectorsX * budget.SectorsZ;
            var values = new uint[sectors];
            var labels = new string?[sectors];
            var warn = new bool[sectors];
            for (int sz = 0; sz < budget.SectorsZ; sz++)
            {
                for (int sx = 0; sx < budget.SectorsX; sx++)
                {
                    int i = sz * budget.SectorsX + sx;
                    uint count = budget.Count(sx, sz);
                    values[i] = count;
                    warn[i] = budget.IsOverBudget(sx, sz);
                    string detail = budget.TypeCounts.Length > 0
                        ? $"\n{budget.TypeCount(sx, sz)} {(budget.TypeCount(sx, sz) == 1 ? "type" : "types")} · {budget.PinnedCount(sx, sz)} pinned"
                        : string.Empty;
                    labels[i] = count > 0 || warn[i] ? $"{count}{detail}" : null;
                }
            }
            return new MapSectorOverlay("Budget", budget.SectorsX, budget.SectorsZ, budget.OriginX, budget.OriginZ, budget.SectorMeters,
                values, labels, warn);
        }

        private string PathOf(AssetId id) => _registry.TryGetAsset(id, out AssetRecord record)
            ? record.Path
            : throw new InvalidOperationException($"Asset {id} is not in the registry (save it first).");

        private string? ProductPath(AssetId levelId)
        {
            if (!_registry.TryGetAsset(levelId, out AssetRecord record))
            {
                return null;
            }
            return _mount.TryResolve(PlacementBakeRunner.DefaultOutputPath(record.Path), out string real) ? real : null;
        }

        private string CookLevelTerrain(AssetId levelId)
        {
            string levelPath = PathOf(levelId);
            if (!_mount.TryResolve(levelPath, out string levelReal) || !File.Exists(levelReal) || _serializer.Read(levelReal) is not EntityAsset level)
            {
                throw new InvalidOperationException($"Level is not saved yet: {levelPath}");
            }
            string terrainPath = PlacementTerrainCook.FindTerrainPath(level, Schema, _registry)
                ?? throw new InvalidOperationException("The saved level has no TerrainComponent.");
            if (!_registry.TryGetAsset(terrainPath, out AssetRecord terrainRecord) || !_mount.TryResolve(terrainRecord.Path, out string terrainReal)
                || !File.Exists(terrainReal))
            {
                throw new InvalidOperationException($"Terrain asset not found: {terrainPath}");
            }
            return PlacementTerrainCook.CookToIntermediate(_types, _registry, _mount, terrainRecord, terrainReal, null);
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
