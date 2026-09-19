using System;
using System.Collections.Generic;
using System.IO;
using ZenEditor.Core;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Serialization;
using ZenEditor.Primitives;
using ZenEditor.Reflection;

namespace ZenEditor.Placement.Heatmap
{
    /// <summary>
    /// ヒートマップ/焼きが読む cooked 地形(WorldData の真実)を用意する共通手順。地形の型は wire ID から引く
    /// (ZenEditor.Terrain へ依存しない)。出力は <c>Intermediate/Cooked/&lt;guid&gt;.znasset</c>(焼きと同じ場所)。
    /// </summary>
    public static class PlacementTerrainCook
    {
        /// <summary>地形アセットをランタイム配置へ cook し、cooked ファイルの実パスを返す。失敗は例外(理由付き)。</summary>
        public static string CookToIntermediate(IAssetTypeRegistry types, IAssetRegistry registry, IContentMount mount,
            AssetRecord terrainRecord, string terrainReal, Action<string>? log)
        {
            if (!types.TryGetTypeByWireId(terrainRecord.TypeId, out Type? terrainType) || terrainType == null
                || !types.TryGetType(terrainType, out AssetTypeDescriptor descriptor) || descriptor.Cooker == null)
            {
                throw new InvalidOperationException("Terrain asset type has no cooker registered.");
            }
            if (!EditorPaths.HasProject)
            {
                throw new InvalidOperationException("A project is required (--project <dir|.znproj>).");
            }
            string outDir = Path.Combine(EditorPaths.IntermediateDir, "Cooked");
            Directory.CreateDirectory(outDir);
            string outFile = Path.Combine(outDir, terrainRecord.AssetId.ToString() + AssetFile.Extension);
            var cookContext = new AssetCookContext
            {
                AssetFilePath = terrainReal,
                OutputPath = outFile,
                Options = descriptor.Cooker.CreateDefaultOptions(),
                DependencyPathResolver = depId =>
                    registry.TryGetAsset(depId, out AssetRecord depRecord)
                    && mount.TryResolve(depRecord.Path, out string depReal) && !string.IsNullOrEmpty(depReal)
                        ? Path.GetFullPath(depReal) : null,
            };
            AssetCookResult cook = AssetCookDriver.Cook(descriptor.Cooker, cookContext, log ?? (_ => { }));
            if (!cook.Success)
            {
                throw new InvalidOperationException("Terrain cook failed: " + string.Join("; ", cook.Errors));
            }
            return outFile;
        }

        /// <summary>
        /// レベルの永続 DTO から最初の TerrainComponent の <c>_terrain</c>(アセット仮想パス)を読む(headless 経路)。
        /// スキーマ(TypeRegistry)が無い/該当なしは null。
        /// </summary>
        public static string? FindTerrainPath(EntityAsset level, TypeRegistry? schema, IAssetRegistry registry)
        {
            if (schema == null)
            {
                return null;
            }
            ZnClass? terrainClass = schema.FindClass(new TypeId("TerrainComponent"));
            if (terrainClass == null)
            {
                return null;
            }
            foreach (EntityRecord entity in Flatten(level.Persisted))
            {
                foreach (ComponentRecord component in entity.Components)
                {
                    if (component.TypeName != "TerrainComponent")
                    {
                        continue;
                    }
                    var values = new StructValue();
                    try
                    {
                        StructValueTaggedCodec.Decode(component.Fields, terrainClass, values, schema);
                    }
                    catch (Exception)
                    {
                        continue;
                    }
                    if (TryReadTerrainId(values, out AssetId terrainId) && registry.TryGetAsset(terrainId, out AssetRecord record))
                    {
                        return record.Path;
                    }
                }
            }
            return null;
        }

        /// <summary>TerrainComponent の値(<c>_terrain</c>)からアセット id を読む。ライブ Entity 木(エディタ)でも同じ。</summary>
        public static bool TryReadTerrainId(StructValue values, out AssetId terrainId)
        {
            terrainId = default;
            return values.Field("_terrain") is ScalarValue scalar && AssetId.TryParse(scalar.Boxed?.ToString(), out terrainId);
        }

        private static IEnumerable<EntityRecord> Flatten(IEnumerable<EntityRecord> records)
        {
            foreach (EntityRecord record in records)
            {
                yield return record;
                foreach (EntityRecord child in Flatten(record.Children))
                {
                    yield return child;
                }
            }
        }
    }
}
