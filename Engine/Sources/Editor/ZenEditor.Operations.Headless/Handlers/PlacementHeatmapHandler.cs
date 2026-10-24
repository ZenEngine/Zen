using System;
using System.IO;
using System.Threading.Tasks;
using ZenEditor.Core;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Serialization;
using ZenEditor.Operations;
using ZenEditor.Operations.Contracts;
using ZenEditor.Placement.Heatmap;
using ZenEditor.Placement.Model;
using ZenEditor.Placement.Recipe;
using ZenEditor.Primitives;
using ZenEditor.Reflection;

namespace ZenEditor.Operations.Headless.Handlers
{
    /// <summary>
    /// <c>placement.heatmap</c> の headless 実装(§8 ヒートマップ)。手順: レベル → 地形(--terrain か TerrainComponent)→ cook →
    /// バイオームのレイヤー列をレシピ('PLRC')へ → Zen-PlacementBakeHost の <c>ZenPlacementHeatmap</c>(焼きと同じ WorldData view・
    /// 同じ決定実装)で u16 raw → PNG(固定ランプ)。World Partition の地図オーバーレイと同じ経路(<see cref="PlacementHeatmapRunner"/>)。
    /// </summary>
    internal sealed class PlacementHeatmapHandler(IContentMount mount, IAssetRegistry registry, IAssetTypeRegistry types,
        AssetSerializer serializer, IServiceProvider services)
        : IOperationHandler<PlacementHeatmapRequest, PlacementHeatmapResponse>
    {
        public Task<PlacementHeatmapResponse> HandleAsync(PlacementHeatmapRequest request, OperationContext context)
        {
            if (!NativePlacementBake.IsAvailable(out string? nativeError))
            {
                throw new OperationException(nativeError!);
            }
            if (!mount.TryResolve(request.LevelPath, out string levelReal) || string.IsNullOrEmpty(levelReal) || !File.Exists(levelReal))
            {
                throw new OperationException($"Level asset not found: {request.LevelPath}");
            }
            if (serializer.Read(levelReal) is not EntityAsset level)
            {
                throw new OperationException($"Not a level asset: {request.LevelPath}");
            }
            if (string.IsNullOrWhiteSpace(request.VegetationSet))
            {
                throw new OperationException("--set <virtualPath> is required.");
            }
            if (string.IsNullOrWhiteSpace(request.Out))
            {
                throw new OperationException("--out <png> is required.");
            }

            // ---- 地形 ----
            string terrainPath = request.Terrain
                ?? PlacementTerrainCook.FindTerrainPath(level, services.GetService(typeof(TypeRegistry)) as TypeRegistry, registry)
                ?? throw new OperationException("No TerrainComponent found in the level; pass --terrain <virtualPath>.");
            if (!registry.TryGetAsset(terrainPath, out AssetRecord terrainRecord)
                || !mount.TryResolve(terrainRecord.Path, out string terrainReal) || !File.Exists(terrainReal))
            {
                throw new OperationException($"Terrain asset not found: {terrainPath}");
            }
            string terrainCooked;
            try
            {
                terrainCooked = PlacementTerrainCook.CookToIntermediate(types, registry, mount, terrainRecord, terrainReal, context.Info);
            }
            catch (InvalidOperationException e)
            {
                throw new OperationException(e.Message);
            }

            // ---- 植生セット ----
            if (!mount.TryResolve(request.VegetationSet, out string biomeReal) || !File.Exists(biomeReal) || serializer.Read(biomeReal) is not VegetationSetAsset biome)
            {
                throw new OperationException($"Vegetation set not found: {request.VegetationSet}");
            }
            if (request.Layer < 0 || request.Layer >= biome.Layers.Count)
            {
                throw new OperationException($"--layer {request.Layer} is out of range (the vegetation set has {biome.Layers.Count} layers).");
            }

            uint texelsPerSector = (uint)Math.Clamp(request.TexelsPerSector ?? (int)PlacementHeatmap.DefaultTexelsPerSector, 1, 256);
            string outPng = Path.GetFullPath(request.Out);
            PlacementHeatmapResult result;
            try
            {
                result = PlacementHeatmapRunner.Run(biome, request.Layer, terrainCooked, texelsPerSector, ResolveGraph, outPng);
            }
            catch (InvalidOperationException e)
            {
                throw new OperationException(e.Message);
            }
            return Task.FromResult(new PlacementHeatmapResponse(request.LevelPath, request.VegetationSet, request.Layer, outPng, result.RawPath,
                result.Width, result.Height, result.OriginX, result.OriginZ, result.SectorsX, result.SectorsZ));
        }

        private PlacementGraphAsset? ResolveGraph(AssetId id)
        {
            if (!registry.TryGetAsset(id, out AssetRecord record) || !mount.TryResolve(record.Path, out string real) || !File.Exists(real))
            {
                return null;
            }
            return serializer.Read(real) as PlacementGraphAsset;
        }
    }
}
