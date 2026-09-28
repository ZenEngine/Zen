using System;
using System.IO;
using ZenEditor.Core;
using ZenEditor.Core.Assets;
using ZenEditor.Primitives;
using ZenEditor.Image;
using ZenEditor.Placement.Model;
using ZenEditor.Placement.Recipe;

namespace ZenEditor.Placement.Heatmap
{
    /// <summary>ヒートマップ 1 回分の結果(raw と PNG の実パス・寸法・地形原点・セクタ数)。</summary>
    public sealed record PlacementHeatmapResult(string RawPath, string? PngPath, int Width, int Height, ushort[] Values,
        float OriginX, float OriginZ, int SectorsX, int SectorsZ)
    {
        /// <summary>テクセル 1 辺の m。</summary>
        public double MetersPerTexel => SectorsX > 0 ? 128.0 * SectorsX / Width : 4.0;
    }

    /// <summary>
    /// バイオームの 1 レイヤー → レシピ('PLRC')→ 焼きホスト <c>ZenPlacementHeatmap</c> → raw(+ PNG)。
    /// CLI(<c>placement.heatmap</c>)と World Partition 地図のオーバーレイが共用する。
    /// </summary>
    public static class PlacementHeatmapRunner
    {
        /// <summary>
        /// 評価して raw を <c>Intermediate/Placement/</c> に書き、<paramref name="pngPath"/> があれば PNG も書く。
        /// 失敗は <see cref="InvalidOperationException"/>(理由付き)。
        /// </summary>
        public static PlacementHeatmapResult Run(VegetationSetAsset biome, int layerIndex, string terrainCookedPath, uint texelsPerSector,
            Func<AssetId, PlacementGraphAsset?>? resolveGraph, string? pngPath)
        {
            if (!NativePlacementBake.IsAvailable(out string? nativeError))
            {
                throw new InvalidOperationException(nativeError);
            }
            if (layerIndex < 0 || layerIndex >= biome.Layers.Count)
            {
                throw new InvalidOperationException($"layer {layerIndex} is out of range (the vegetation set has {biome.Layers.Count} layers).");
            }
            // レシピは植生セット全体(index = レイヤー index のまま)。子レイヤー index 参照が壊れない。
            // ヒートマップ = viability の診断なので、バイオーム名が解決できなくても止めない(どこでも扱い)。
            ZenEditor.Terrain.BiomeBinding binding;
            try
            {
                binding = ZenEditor.Terrain.TerrainBiomes.Current.Resolve(biome.Biome, ZenEditor.Terrain.TerrainAttributes.Current);
            }
            catch (InvalidOperationException)
            {
                binding = ZenEditor.Terrain.BiomeBinding.Any;
            }
            byte[] recipe = PlacementRecipeWriter.Write(biome.Layers, resolveGraph, binding);
            string tempDir = Path.Combine(EditorPaths.HasProject ? EditorPaths.IntermediateDir : Path.GetTempPath(), "Placement");
            Directory.CreateDirectory(tempDir);
            string stem = (biome.AssetId.IsValid ? biome.AssetId.ToString() : "biome") + "_L" + layerIndex;
            string recipePath = Path.Combine(tempDir, stem + ".plrc");
            string rawPath = Path.Combine(tempDir, stem + ".heatmap");
            File.WriteAllBytes(recipePath, recipe);

            var origin = new float[3];
            int code = NativePlacementBake.ZenPlacementHeatmap(recipePath, terrainCookedPath, (uint)layerIndex, texelsPerSector, rawPath,
                origin, out uint sectorsX, out uint sectorsZ);
            if (code != 0)
            {
                throw new InvalidOperationException("Placement heat map failed: " + NativePlacementBake.DescribeCode(code));
            }
            byte[] raw = File.ReadAllBytes(rawPath);
            if (!PlacementHeatmap.TryReadRaw(raw, out int w, out int h, out ushort[] values))
            {
                throw new InvalidOperationException("Placement heat map raw is malformed: " + rawPath);
            }
            if (pngPath != null)
            {
                Directory.CreateDirectory(Path.GetDirectoryName(pngPath) ?? ".");
                File.WriteAllBytes(pngPath, PngEncoder.EncodeRgba(PlacementHeatmap.ToRgba(values, w, h), w, h));
            }
            return new PlacementHeatmapResult(rawPath, pngPath, w, h, values, origin[0], origin[2], (int)sectorsX, (int)sectorsZ);
        }
    }
}
