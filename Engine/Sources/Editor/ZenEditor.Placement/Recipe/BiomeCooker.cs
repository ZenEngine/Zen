using System;
using System.Collections.Generic;
using System.IO;
using ZenEditor.Core.Assets;
using ZenEditor.Placement.Model;
using ZenEditor.Primitives;

namespace ZenEditor.Placement.Recipe
{
    /// <summary>
    /// BiomeAsset の cook(in-proc): レイヤー定義(グラフはコンパイル済み命令列へ)を 'PLRC' レシピにして product 封筒へ包む。
    /// ランタイム(ResBiome)はレシピをそのまま読み、Runtime tier の層を GPU 生成する(Docs/Design/ProceduralLandscape.md §7)。
    /// 種のメッシュは Hard import に入れる(ロード時の fan-out が閉包へ含める = 結線層は TryGet で観測するだけでよい)。
    /// グラフ参照は cook 時に畳むので依存パスとして解決し(<see cref="AssetCookContext.DependencyPathResolver"/>)、product には出ない。
    /// </summary>
    public sealed class BiomeCooker : AssetCooker<BiomeAsset>
    {
        private readonly AssetSerializer _serializer;

        public BiomeCooker(IAssetTypeRegistry types) : base(types) => _serializer = new AssetSerializer(types);

        /// <summary>レシピ形式が変わったら上げる(全バイオームが再 cook される)。</summary>
        public override string CacheStamp => "biome-recipe-v" + PlacementRecipeWriter.Version;

        public override AssetCookResult Cook(BiomeAsset asset, AssetCookContext context)
        {
            if (!AssetFile.TryReadHeader(context.AssetFilePath, out AssetFileHeader source))
            {
                return AssetCookResult.Fail($"Could not read source header '{context.AssetFilePath}'.");
            }
            byte[] recipe;
            try
            {
                recipe = PlacementRecipeWriter.Write(asset.Layers, id => ResolveGraph(id, context));
            }
            catch (Exception e) when (e is InvalidOperationException or ArgumentException or KeyNotFoundException)
            {
                return AssetCookResult.Fail("Biome recipe: " + e.Message);
            }
            var header = new AssetFileHeader
            {
                AssetId = source.AssetId,
                AssetTypeId = source.AssetTypeId,
                SchemaVersion = PlacementRecipeWriter.Version,
                IsProduct = true,
            };
            var seen = new HashSet<AssetId>();
            foreach (PlacementLayerDefinition layer in asset.Layers)
            {
                foreach (PlacementSpeciesDefinition species in layer.Species)
                {
                    if (species.Mesh.IsValid && seen.Add(species.Mesh.Value))
                    {
                        header.Imports.Add(new AssetImport(species.Mesh.Value, AssetRefKind.Hard));
                    }
                }
            }
            string? directory = Path.GetDirectoryName(context.OutputPath);
            if (!string.IsNullOrEmpty(directory))
            {
                Directory.CreateDirectory(directory);
            }
            File.WriteAllBytes(context.OutputPath, AssetFile.ToBytes(header, recipe));
            return new AssetCookResult { Dependencies = new List<AssetId>(seen) };
        }

        private PlacementGraphAsset? ResolveGraph(AssetId id, AssetCookContext context)
        {
            string? path = context.DependencyPathResolver?.Invoke(id);
            if (string.IsNullOrEmpty(path) || !File.Exists(path))
            {
                return null;
            }
            return _serializer.Read(path) as PlacementGraphAsset;
        }
    }
}
