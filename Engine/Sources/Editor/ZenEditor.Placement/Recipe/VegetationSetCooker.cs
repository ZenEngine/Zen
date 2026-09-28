using System;
using System.Collections.Generic;
using System.IO;
using ZenEditor.Core.Assets;
using ZenEditor.Placement.Model;
using ZenEditor.Primitives;
using ZenEditor.Terrain;

namespace ZenEditor.Placement.Recipe
{
    /// <summary>
    /// VegetationSetAsset の cook(in-proc): レイヤー定義(グラフはコンパイル済み命令列へ)を 'PLRC' レシピにして product 封筒へ包む。
    /// ランタイム(ResBiome)はレシピをそのまま読み、Runtime tier の層を GPU 生成する(Docs/Design/ProceduralLandscape.md §7)。
    /// 種のメッシュは Hard import に入れる(ロード時の fan-out が閉包へ含める = 結線層は TryGet で観測するだけでよい)。
    /// グラフ参照は cook 時に畳むので依存パスとして解決し(<see cref="AssetCookContext.DependencyPathResolver"/>)、product には出ない。
    /// バイオーム名(<see cref="VegetationSetAsset.Biome"/>)はプロジェクトのバイオーム表で格納層 + ID に解決する(無い名前 = cook 失敗)。
    /// </summary>
    public sealed class VegetationSetCooker : AssetCooker<VegetationSetAsset>
    {
        private readonly AssetSerializer _serializer;

        public VegetationSetCooker(IAssetTypeRegistry types) : base(types) => _serializer = new AssetSerializer(types);

        /// <summary>
        /// レシピ形式 + cook が読むプロジェクト設定(バイオーム表 / 属性表 = 名前 → 層・ID の解決)。設定が変われば全セットが再 cook される
        /// (設定はアセットではないので依存記録に乗らない = stamp に入れる)。
        /// </summary>
        public override string CacheStamp => "vegetation-set-recipe-v" + PlacementRecipeWriter.Version + "-" + ProjectSettingsStamp();

        public static string ProjectSettingsStamp()
        {
            string text = TerrainBiomes.Serialize(TerrainBiomes.Current) + "|" + TerrainAttributes.Serialize(TerrainAttributes.Current);
            byte[] hash = System.Security.Cryptography.SHA256.HashData(System.Text.Encoding.UTF8.GetBytes(text));
            return Convert.ToHexString(hash, 0, 8);
        }

        public override AssetCookResult Cook(VegetationSetAsset asset, AssetCookContext context)
        {
            if (!AssetFile.TryReadHeader(context.AssetFilePath, out AssetFileHeader source))
            {
                return AssetCookResult.Fail($"Could not read source header '{context.AssetFilePath}'.");
            }
            byte[] recipe;
            try
            {
                BiomeBinding biome = TerrainBiomes.Current.Resolve(asset.Biome, TerrainAttributes.Current);
                recipe = PlacementRecipeWriter.Write(asset.Layers, id => ResolveGraph(id, context), biome);
            }
            catch (Exception e) when (e is InvalidOperationException or ArgumentException or KeyNotFoundException)
            {
                return AssetCookResult.Fail("Vegetation set recipe: " + e.Message);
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
