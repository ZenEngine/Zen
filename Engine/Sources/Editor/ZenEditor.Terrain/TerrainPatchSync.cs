using System;
using System.Collections.Generic;
using System.Globalization;
using ZenEditor.Core.Assets;
using ZenEditor.Mathematics;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Entities;

namespace ZenEditor.Terrain
{
    /// <summary>レベルの TerrainPatchComponent(地形ボリューム)1 個の写し(所有 Entity のワールド TRS 込み)。</summary>
    public sealed class TerrainPatchSource
    {
        /// <summary>"patch:&lt;entity&gt;/&lt;component&gt;"(<see cref="TerrainPatch.Tag"/>)。</summary>
        public string Tag { get; init; } = string.Empty;
        public TerrainPatchShape Shape { get; init; } = TerrainPatchShape.Circle;
        public float HalfSizeX { get; init; } = 16.0f;
        public float HalfSizeZ { get; init; } = 16.0f;
        public float CornerRadius { get; init; } = 4.0f;
        public float Falloff { get; init; } = 0.25f;
        public int Priority { get; init; }
        public bool AffectHeight { get; init; }
        public TerrainPatchBlend HeightBlend { get; init; } = TerrainPatchBlend.Alpha;
        public float HeightOffset { get; init; }
        public int MaterialId { get; init; } = 255;
        public float WeightScale { get; init; } = 1.0f;
        /// <summary>塗る属性の名前(空 = 塗らない)。スロットは <see cref="TerrainAttributeTable"/> で解決する。</summary>
        public string PaintAttribute { get; init; } = string.Empty;
        public int PaintValue { get; init; }
        public TerrainPatchBlend PaintBlend { get; init; } = TerrainPatchBlend.Alpha;
        /// <summary>所有 Entity のワールド TRS(中心 = T、向き = R の Y 回転、半サイズには S の X/Z を掛ける)。</summary>
        public TerrainEntityTransform World { get; init; } = TerrainEntityTransform.Identity;
        public int Order { get; init; }
    }

    /// <summary>
    /// レベルの <c>TerrainPatchComponent</c>(地形ボリューム。ProceduralLandscape.md §13.15)を地形アセットの
    /// <see cref="TerrainAsset.Patches"/> へ写す純ロジック(<see cref="TerrainSplineSync"/> と同じ形)。
    /// <list type="bullet">
    /// <item>Tag が <see cref="TerrainPatch.ComponentTagPrefix"/> で始まる要素はここが所有する(作り直す)。手置き / 配置の生成分は残す。</item>
    /// <item>高さかマテリアルに触るボリュームが 1 つでもあれば Patches 編集層 "Volumes" を(無ければ)足す(cook はこの層で高さ/マテリアルを焼く)。</item>
    /// <item>属性ペイントは名前 → スロット(<paramref name="attributes"/>)。無い名前は塗らない(スロット −1)。</item>
    /// <item>結果が今の内容と同じなら何も変えず false。</item>
    /// </list>
    /// </summary>
    public static class TerrainPatchSync
    {
        public const string VolumesLayerName = "Volumes";

        public static bool Apply(TerrainAsset terrain, Vector3 terrainTranslation, IReadOnlyList<TerrainPatchSource> sources, TerrainAttributeTable? attributes = null)
        {
            attributes ??= TerrainAttributes.Current;
            var generated = new List<TerrainPatch>();
            var originOffset = new Vector3(terrainTranslation.X + terrain.OriginX, terrainTranslation.Y + terrain.OriginY, terrainTranslation.Z + terrain.OriginZ);
            var ordered = new List<TerrainPatchSource>(sources);
            ordered.Sort((a, b) => a.Order.CompareTo(b.Order));
            bool needsLayer = false;
            foreach (TerrainPatchSource source in ordered)
            {
                TerrainPatch patch = Build(source, originOffset, attributes);
                generated.Add(patch);
                needsLayer |= source.AffectHeight || patch.MaterialId != 255;
            }
            bool changed = false;
            if (needsLayer && FindLayer(terrain) == null)
            {
                terrain.AddGeneratedLayer(TerrainEditLayerKind.Patches, VolumesLayerName);
                changed = true;
            }
            var next = new List<TerrainPatch>(terrain.Patches.Count + generated.Count);
            foreach (TerrainPatch existing in terrain.Patches)
            {
                if (!existing.IsComponentGenerated)
                {
                    next.Add(existing);
                }
            }
            next.AddRange(generated);
            if (changed || !SamePatches(terrain.Patches, next))
            {
                terrain.Patches.Clear();
                terrain.Patches.AddRange(next);
                changed = true;
            }
            return changed;
        }

        private static TerrainEditLayer? FindLayer(TerrainAsset terrain)
        {
            foreach (TerrainEditLayer layer in terrain.EditLayers)
            {
                if (layer.Kind == TerrainEditLayerKind.Patches)
                {
                    return layer;
                }
            }
            return null;
        }

        private static TerrainPatch Build(TerrainPatchSource source, Vector3 originOffset, TerrainAttributeTable attributes)
        {
            TerrainEntityTransform world = source.World;
            // 向き = ワールド回転の Y 成分(XZ 平面の回転角)。半サイズにはスケールの X/Z を掛ける。
            Vector3 fwd = world.R.RotateVector(new Vector3(1.0f, 0.0f, 0.0f));
            float yawDeg = MathF.Atan2(fwd.Z, fwd.X) * (180.0f / MathF.PI);
            int paintSlot = -1;
            if (!string.IsNullOrWhiteSpace(source.PaintAttribute) && attributes.TryResolveSlot(source.PaintAttribute, 0, out int slot))
            {
                paintSlot = slot;
            }
            // 高さ: 目標 = Entity の Y(Alpha/Min/Max)、Additive = オフセット。高さに触らない = Additive 0(マテリアル/属性だけ)。
            float heightValue = !source.AffectHeight ? 0.0f
                : source.HeightBlend == TerrainPatchBlend.Additive ? source.HeightOffset : world.T.Y - originOffset.Y;
            return new TerrainPatch
            {
                Shape = source.Shape,
                CenterX = Round(world.T.X - originOffset.X),
                CenterZ = Round(world.T.Z - originOffset.Z),
                HalfSizeX = Round(Math.Max(0.01f, source.HalfSizeX * Math.Abs(world.S.X))),
                HalfSizeZ = Round(Math.Max(0.01f, source.HalfSizeZ * Math.Abs(world.S.Z))),
                RotationDeg = Round(yawDeg),
                CornerRadius = Round(Math.Max(0.0f, source.CornerRadius)),
                Falloff = Math.Clamp(source.Falloff, 0.0f, 1.0f),
                Blend = source.AffectHeight ? source.HeightBlend : TerrainPatchBlend.Additive,
                Priority = source.Priority,
                HeightValue = Round(heightValue),
                MaterialId = Math.Clamp(source.MaterialId, 0, 255),
                WeightScale = Math.Clamp(source.WeightScale, 0.0f, 1.0f),
                PaintSlot = paintSlot,
                PaintValue = Math.Clamp(source.PaintValue, 0, 255),
                PaintBlend = source.PaintBlend,
                Tag = source.Tag,
            };
        }

        private static float Round(float v) => MathF.Round(v, 3);

        private static bool SamePatches(IReadOnlyList<TerrainPatch> a, IReadOnlyList<TerrainPatch> b)
        {
            if (a.Count != b.Count)
            {
                return false;
            }
            for (int i = 0; i < a.Count; i++)
            {
                if (!ReferenceEquals(a[i], b[i]) && !Same(a[i], b[i]))
                {
                    return false;
                }
            }
            return true;
        }

        private static bool Same(TerrainPatch p, TerrainPatch q) =>
            p.Shape == q.Shape && p.CenterX == q.CenterX && p.CenterZ == q.CenterZ && p.HalfSizeX == q.HalfSizeX && p.HalfSizeZ == q.HalfSizeZ
            && p.RotationDeg == q.RotationDeg && p.CornerRadius == q.CornerRadius && p.Falloff == q.Falloff && p.Blend == q.Blend
            && p.Priority == q.Priority && p.HeightValue == q.HeightValue && p.MaterialId == q.MaterialId && p.WeightScale == q.WeightScale
            && p.PaintSlot == q.PaintSlot && p.PaintValue == q.PaintValue && p.PaintBlend == q.PaintBlend
            && string.Equals(p.Tag, q.Tag, StringComparison.Ordinal);

        public static string TagOf(ulong entityId, ulong componentId) =>
            TerrainPatch.ComponentTagPrefix + entityId.ToString(CultureInfo.InvariantCulture) + "/" + componentId.ToString(CultureInfo.InvariantCulture);
    }

    /// <summary>レベル文書から <see cref="TerrainPatchSource"/> と地形 Entity を読む(型名 <c>TerrainPatchComponent</c>)。</summary>
    public static class TerrainPatchDocumentReader
    {
        public const string TerrainPatchTypeName = "TerrainPatchComponent";

        public static void Read(EntityAsset level, List<TerrainPatchSource> patches, List<TerrainSplineDocumentReader.TerrainRef> terrains)
        {
            int order = 0;
            foreach (Entity root in level.Entities)
            {
                Visit(root, TerrainEntityTransform.Identity, patches, terrains, ref order);
            }
        }

        private static void Visit(Entity entity, in TerrainEntityTransform parent, List<TerrainPatchSource> patches,
            List<TerrainSplineDocumentReader.TerrainRef> terrains, ref int order)
        {
            TerrainEntityTransform world = parent;
            if (TerrainSplineDocumentReader.TryReadLocal(entity, out TerrainEntityTransform local))
            {
                world = parent.Compose(local);
            }
            foreach (ComponentInstance component in entity.Components)
            {
                if (string.Equals(component.Type.Name, TerrainSplineDocumentReader.TerrainTypeName, StringComparison.Ordinal))
                {
                    if (component.Values.Field("_terrain") is ScalarValue scalar && AssetId.TryParse(scalar.Boxed?.ToString(), out AssetId terrainId) && terrainId.IsValid)
                    {
                        terrains.Add(new TerrainSplineDocumentReader.TerrainRef(entity.Id, terrainId, world.T));
                    }
                    continue;
                }
                if (!string.Equals(component.Type.Name, TerrainPatchTypeName, StringComparison.Ordinal))
                {
                    continue;
                }
                StructValue v = component.Values;
                patches.Add(new TerrainPatchSource
                {
                    Tag = TerrainPatchSync.TagOf(entity.Id.Value, component.Id.Value),
                    Shape = (TerrainPatchShape)Math.Clamp(TerrainSplineDocumentReader.ReadInt(v.Field("_shape"), 0), 0, 1),
                    HalfSizeX = TerrainSplineDocumentReader.ReadFloat(v.Field("_halfSizeX"), 16.0f),
                    HalfSizeZ = TerrainSplineDocumentReader.ReadFloat(v.Field("_halfSizeZ"), 16.0f),
                    CornerRadius = TerrainSplineDocumentReader.ReadFloat(v.Field("_cornerRadius"), 4.0f),
                    Falloff = TerrainSplineDocumentReader.ReadFloat(v.Field("_falloff"), 0.25f),
                    Priority = (int)TerrainSplineDocumentReader.ReadInt(v.Field("_priority"), 0),
                    AffectHeight = TerrainSplineDocumentReader.ReadBool(v.Field("_affectHeight"), false),
                    HeightBlend = (TerrainPatchBlend)Math.Clamp(TerrainSplineDocumentReader.ReadInt(v.Field("_heightBlend"), 0), 0, 3),
                    HeightOffset = TerrainSplineDocumentReader.ReadFloat(v.Field("_heightOffset"), 0.0f),
                    MaterialId = (int)TerrainSplineDocumentReader.ReadInt(v.Field("_materialId"), 255),
                    WeightScale = TerrainSplineDocumentReader.ReadFloat(v.Field("_weightScale"), 1.0f),
                    PaintAttribute = v.Field("_paintAttribute") is ScalarValue s && s.Boxed != null ? s.AsString() ?? string.Empty : string.Empty,
                    PaintValue = (int)TerrainSplineDocumentReader.ReadInt(v.Field("_paintValue"), 0),
                    PaintBlend = (TerrainPatchBlend)Math.Clamp(TerrainSplineDocumentReader.ReadInt(v.Field("_paintBlend"), 0), 0, 3),
                    World = world,
                    Order = order++,
                });
            }
            foreach (Entity child in entity.Children)
            {
                Visit(child, world, patches, terrains, ref order);
            }
        }
    }
}
