using System;
using System.Threading.Tasks;
using ZenEditor.Core;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Serialization;
using ZenEditor.Operations;
using ZenEditor.Operations.Contracts;
using ZenEditor.Placement.Recipe;
using ZenEditor.Reflection;

namespace ZenEditor.Operations.Headless.Handlers
{
    /// <summary>
    /// <c>bake-placement</c> の headless 実装(Docs/Design/ProceduralLandscape.md §6/§8「焼き」)。手順の本体は
    /// <see cref="PlacementBakeRunner"/>(World Partition 地図の「Bake Placement」と共用)。ここは引数の解釈と例外の変換だけ。
    /// </summary>
    internal sealed class BakePlacementHandler(IContentMount mount, IAssetRegistry registry, IAssetTypeRegistry types,
        AssetSerializer serializer, IServiceProvider services)
        : IOperationHandler<BakePlacementRequest, BakePlacementResponse>
    {
        public Task<BakePlacementResponse> HandleAsync(BakePlacementRequest request, OperationContext context)
        {
            PlacementSectorRect? region = null;
            if (request.Region is { Length: > 0 } r)
            {
                if (r.Length != 4)
                {
                    throw new OperationException("region expects 4 sector indices [minX, minZ, maxX, maxZ]", OperationExitCode.InvalidArguments);
                }
                // 順不同の対角でもよい。
                region = new PlacementSectorRect(Math.Min(r[0], r[2]), Math.Min(r[1], r[3]), Math.Max(r[0], r[2]), Math.Max(r[1], r[3]));
            }
            var options = new PlacementBakeOptions
            {
                LevelPath = request.LevelPath,
                VegetationSets = string.IsNullOrWhiteSpace(request.VegetationSets)
                    ? Array.Empty<string>()
                    : request.VegetationSets.Split(',', StringSplitOptions.RemoveEmptyEntries | StringSplitOptions.TrimEntries),
                Terrain = request.Terrain,
                Out = request.Out,
                Full = request.Full,
                Seed = request.Seed ?? 1,
                NoWriteTerrain = request.NoWriteTerrain,
                Region = region,
            };
            var runner = new PlacementBakeRunner(mount, registry, types, serializer, services.GetService(typeof(TypeRegistry)) as TypeRegistry);
            PlacementBakeOutcome outcome;
            try
            {
                outcome = runner.Run(options, context.Info, context.Warning);
            }
            catch (InvalidOperationException e)
            {
                throw new OperationException(e.Message);
            }
            return Task.FromResult(new BakePlacementResponse(outcome.LevelPath, outcome.OutputFile, outcome.TerrainCooked, outcome.LayerCount,
                outcome.BakedSectors, outcome.Instances, outcome.TerrainWritten, outcome.RootPatches));
        }
    }
}
