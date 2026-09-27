using System;
using System.Collections.Generic;
using System.Globalization;
using ZenEditor.Core.Assets;
using ZenEditor.Mathematics;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Entities;

namespace ZenEditor.Terrain
{
    /// <summary>レベルの TerrainSplineComponent 1 個(所有 Entity の SplineComponent とワールド TRS 込み)。文書から読んだ写し。</summary>
    public sealed class TerrainSplineSource
    {
        /// <summary>"spline:&lt;entity&gt;/&lt;component&gt;"(<see cref="TerrainSpline.Tag"/>)。</summary>
        public string Tag { get; init; } = string.Empty;
        public TerrainSplineKind Kind { get; init; } = TerrainSplineKind.Road;
        public float HalfWidth { get; init; } = 3.0f;
        public float Shoulder { get; init; } = 2.0f;
        public float EmbankmentDrop { get; init; }
        public float Depth { get; init; } = 1.0f;
        public float BankHeight { get; init; } = 0.5f;
        public int MaterialId { get; init; } = 255;
        /// <summary>0 = Auto(種類から決める)、1..4 = <see cref="TerrainPatchBlend"/> + 1(C++ TerrainSplineBlend)。</summary>
        public int Blend { get; init; }
        public int Priority { get; init; }
        public bool AffectHeight { get; init; } = true;
        public float SampleSpacing { get; init; } = 1.0f;
        /// <summary>true = 高さはその場所の地形に従う(cooker が解決)。Height は River の −depth 等のオフセットになる。</summary>
        public bool FollowTerrain { get; init; } = true;
        /// <summary>制御点ごとの幅の倍率(index = 点。無い点は 1)。</summary>
        public IReadOnlyList<float> PointWidthScales { get; init; } = Array.Empty<float>();
        public bool Closed { get; init; }
        /// <summary>制御点(所有 Entity のローカル)。</summary>
        public IReadOnlyList<SplineControlPoint> Points { get; init; } = Array.Empty<SplineControlPoint>();
        /// <summary>所有 Entity のワールド TRS。</summary>
        public TerrainEntityTransform World { get; init; } = TerrainEntityTransform.Identity;
        /// <summary>並び順(同 priority のときの適用順を安定させる)。</summary>
        public int Order { get; init; }
    }

    /// <summary>エンティティのワールド TRS(親子合成済み)。回転はクォータニオン。</summary>
    public readonly record struct TerrainEntityTransform(Vector3 T, Quaternion R, Vector3 S)
    {
        public static readonly TerrainEntityTransform Identity = new(Vector3.Zero, Quaternion.Identity, Vector3.One);

        public TerrainEntityTransform Compose(in TerrainEntityTransform local) => new(
            T + R.RotateVector(S * local.T),
            (R * local.R).Normalized(),
            S * local.S);

        public Vector3 Apply(Vector3 p) => T + R.RotateVector(S * p);
    }

    /// <summary>
    /// レベルの <c>TerrainSplineComponent</c> を地形アセットの生成物 <see cref="TerrainAsset.Splines"/> へ写す純ロジック
    /// (Docs/Design/ProceduralLandscape.md §13.2)。
    /// <list type="bullet">
    /// <item>Tag が <see cref="TerrainSpline.ComponentTagPrefix"/> で始まる要素はここが所有する(作り直す)。手で足した要素は残す。</item>
    /// <item>種類ごとに Splines 編集層 "Road" / "River" / "Spline" を(無ければ)足し、<see cref="TerrainSpline.LayerId"/> で束縛する。</item>
    /// <item>曲線は <see cref="SplineCurveEval"/> で SampleSpacing m ごとの折れ線にし、地形原点基準の m と高さ場の m へ換算する。</item>
    /// <item>River: 高さ = 曲線の Y − depth(川底)、法肩の外縁の落ち込み = +depth + bankHeight(土手)、blend Auto = Min(掘るだけ)。</item>
    /// <item>結果が今の内容と同じなら何も変えず false(文書の編集ごとに呼ばれるので、無変更で dirty にしない)。</item>
    /// </list>
    /// </summary>
    public static class TerrainSplineSync
    {
        public const string RoadLayerName = "Road";
        public const string RiverLayerName = "River";
        public const string GenericLayerName = "Spline";
        /// <summary>LOD0 のサンプル間隔(m)。C++ の kTerrainSampleSpacingMeters(TerrainProduct.h)と同値。</summary>
        public const float SampleSpacingMeters = 0.5f;

        /// <summary>
        /// <paramref name="terrain"/> の生成物スプラインを <paramref name="sources"/> から作り直す。
        /// <paramref name="terrainTranslation"/> = 地形 Entity のワールド平行移動(回転/スケールは地形が無視する)。
        /// 戻り値 = アセットを変えたか。
        /// </summary>
        public static bool Apply(TerrainAsset terrain, Vector3 terrainTranslation, IReadOnlyList<TerrainSplineSource> sources)
        {
            var generated = new List<TerrainSpline>();
            var neededLayers = new List<TerrainSplineKind>();
            float extentX = Math.Max(0, terrain.SourceWidth - 1) * SampleSpacingMeters;
            float extentZ = Math.Max(0, terrain.SourceHeight - 1) * SampleSpacingMeters;
            var originOffset = new Vector3(terrainTranslation.X + terrain.OriginX, terrainTranslation.Y + terrain.OriginY, terrainTranslation.Z + terrain.OriginZ);
            var ordered = new List<TerrainSplineSource>(sources);
            ordered.Sort((a, b) => a.Order.CompareTo(b.Order));
            foreach (TerrainSplineSource source in ordered)
            {
                TerrainSpline? spline = Build(source, originOffset, extentX, extentZ, terrain.SourceWidth > 1 && terrain.SourceHeight > 1);
                if (spline == null)
                {
                    continue;
                }
                generated.Add(spline);
                if (!neededLayers.Contains(spline.Kind))
                {
                    neededLayers.Add(spline.Kind);
                }
            }

            bool changed = false;
            // 層: 種類ごとに 1 枚(無ければ末尾 = 最後に適用へ足す。手で消した層は要らなくなるまで足し直す)。
            var layerIds = new Dictionary<TerrainSplineKind, Guid>();
            foreach (TerrainSplineKind kind in neededLayers)
            {
                string name = LayerNameOf(kind);
                TerrainEditLayer? layer = FindLayer(terrain, name);
                if (layer == null)
                {
                    layer = terrain.AddGeneratedLayer(TerrainEditLayerKind.Splines, name);
                    if (layer == null)
                    {
                        continue;
                    }
                    changed = true;
                }
                layerIds[kind] = layer.Id;
            }
            foreach (TerrainSpline spline in generated)
            {
                spline.LayerId = layerIds.TryGetValue(spline.Kind, out Guid id) ? id : Guid.Empty;
            }

            // 生成物の差し替え: 手置き(Tag が接頭辞で始まらない)は位置を保って残す。
            var next = new List<TerrainSpline>(terrain.Splines.Count + generated.Count);
            foreach (TerrainSpline existing in terrain.Splines)
            {
                if (!existing.IsComponentGenerated)
                {
                    next.Add(existing);
                }
            }
            next.AddRange(generated);
            if (changed || !SameSplines(terrain.Splines, next))
            {
                terrain.Splines.Clear();
                terrain.Splines.AddRange(next);
                changed = true;
            }
            return changed;
        }

        public static string LayerNameOf(TerrainSplineKind kind) => kind switch
        {
            TerrainSplineKind.Road => RoadLayerName,
            TerrainSplineKind.Water => RiverLayerName,
            _ => GenericLayerName,
        };

        private static TerrainEditLayer? FindLayer(TerrainAsset terrain, string name)
        {
            foreach (TerrainEditLayer layer in terrain.EditLayers)
            {
                if (layer.Kind == TerrainEditLayerKind.Splines && string.Equals(layer.Name, name, StringComparison.Ordinal))
                {
                    return layer;
                }
            }
            return null;
        }

        /// <summary>1 本を地形の座標系へ写す。地形の範囲(帯の幅ぶん膨らませた AABB)と交わらなければ null。</summary>
        private static TerrainSpline? Build(TerrainSplineSource source, Vector3 originOffset, float extentX, float extentZ, bool hasExtent)
        {
            if (source.Points.Count == 0)
            {
                return null;
            }
            var curve = new SplineCurveEval(source.Points, source.Closed);
            List<(Vector3 Position, float Key)> local = curve.PolylineWithKeys(source.SampleSpacing);
            if (local.Count == 0)
            {
                return null;
            }
            bool river = source.Kind == TerrainSplineKind.Water;
            float halfWidth = Math.Max(0.0f, source.HalfWidth);
            float shoulder = Math.Max(0.0f, source.Shoulder);
            float drop = river ? Math.Max(0.0f, source.Depth) + source.BankHeight : source.EmbankmentDrop;
            float heightBias = river ? -Math.Max(0.0f, source.Depth) : 0.0f;
            var spline = new TerrainSpline
            {
                Kind = source.Kind,
                Closed = source.Closed && local.Count >= 3,
                Priority = source.Priority,
                MaterialId = Math.Clamp(source.MaterialId, 0, 255),
                Tag = source.Tag,
                Blend = ResolveBlend(source),
                FollowTerrain = source.FollowTerrain && source.AffectHeight,
            };
            float minX = float.MaxValue, minZ = float.MaxValue, maxX = float.MinValue, maxZ = float.MinValue;
            int pointCount = source.Points.Count;
            foreach ((Vector3 p, float key) in local)
            {
                Vector3 world = source.World.Apply(p);
                float x = world.X - originOffset.X;
                float z = world.Z - originOffset.Z;
                // 地形に沿う = 高さはオフセット(cooker がその場所の高さを足す)。そうでなければ曲線の Y が目標高さ。
                float h = spline.FollowTerrain ? heightBias : world.Y - originOffset.Y + heightBias;
                if (!source.AffectHeight)
                {
                    h = 0.0f; // Additive 0 = 高さは変えずマテリアル/距離場だけ(Build 側で Blend = Additive)
                }
                float widthScale = WidthScaleAt(source.PointWidthScales, pointCount, source.Closed, key);
                spline.Points.Add(new TerrainSplinePoint
                {
                    X = Round(x),
                    Z = Round(z),
                    Height = Round(h),
                    HalfWidth = Round(halfWidth * widthScale),
                    Shoulder = Round(shoulder),
                    EmbankmentDrop = source.AffectHeight ? Round(drop) : 0.0f,
                });
                minX = Math.Min(minX, x); maxX = Math.Max(maxX, x);
                minZ = Math.Min(minZ, z); maxZ = Math.Max(maxZ, z);
            }
            if (hasExtent)
            {
                float reach = halfWidth + shoulder;
                if (maxX + reach < 0.0f || minX - reach > extentX || maxZ + reach < 0.0f || minZ - reach > extentZ)
                {
                    return null;
                }
            }
            return spline;
        }

        /// <summary>点ごとの幅倍率を入力キーで線形補間する(無い点 = 1・負や 0 は 0 に丸めない = 最小 0.01)。</summary>
        internal static float WidthScaleAt(IReadOnlyList<float> scales, int pointCount, bool closed, float key)
        {
            if (scales.Count == 0 || pointCount == 0)
            {
                return 1.0f;
            }
            float At(int index)
            {
                if (index < 0 || index >= pointCount)
                {
                    return 1.0f;
                }
                return index < scales.Count ? Math.Max(0.01f, scales[index]) : 1.0f;
            }
            int i = (int)MathF.Floor(key);
            float t = key - i;
            int next = closed ? (i + 1) % pointCount : Math.Min(i + 1, pointCount - 1);
            return At(i) + (At(next) - At(i)) * t;
        }

        private static TerrainPatchBlend ResolveBlend(TerrainSplineSource source)
        {
            if (!source.AffectHeight)
            {
                return TerrainPatchBlend.Additive;
            }
            if (source.Blend is >= 1 and <= 4)
            {
                return (TerrainPatchBlend)(source.Blend - 1);
            }
            return source.Kind == TerrainSplineKind.Water ? TerrainPatchBlend.Min : TerrainPatchBlend.Alpha;
        }

        /// <summary>mm 単位に丸めて、ギズモの微小な揺れで毎回 cook が走らないようにする。</summary>
        private static float Round(float v) => MathF.Round(v, 3);

        private static bool SameSplines(IReadOnlyList<TerrainSpline> a, IReadOnlyList<TerrainSpline> b)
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

        private static bool Same(TerrainSpline a, TerrainSpline b)
        {
            if (a.Kind != b.Kind || a.Closed != b.Closed || a.Blend != b.Blend || a.Priority != b.Priority || a.MaterialId != b.MaterialId
                || a.FollowTerrain != b.FollowTerrain || a.LayerId != b.LayerId || !string.Equals(a.Tag, b.Tag, StringComparison.Ordinal) || a.Points.Count != b.Points.Count)
            {
                return false;
            }
            for (int i = 0; i < a.Points.Count; i++)
            {
                TerrainSplinePoint p = a.Points[i], q = b.Points[i];
                if (p.X != q.X || p.Z != q.Z || p.Height != q.Height || p.HalfWidth != q.HalfWidth || p.Shoulder != q.Shoulder || p.EmbankmentDrop != q.EmbankmentDrop)
                {
                    return false;
                }
            }
            return true;
        }

        /// <summary>Tag の組み立て(ランタイムの id を文字列に。10 進)。</summary>
        public static string TagOf(ulong entityId, ulong componentId) =>
            TerrainSpline.ComponentTagPrefix + entityId.ToString(CultureInfo.InvariantCulture) + "/" + componentId.ToString(CultureInfo.InvariantCulture);
    }

    /// <summary>
    /// レベル文書(<see cref="EntityAsset"/> の木)から <see cref="TerrainSplineSource"/> と地形 Entity を読む。
    /// コンポーネントは型名で見る(<c>TerrainSplineComponent</c> / <c>SplineComponent</c> / transform)。
    /// </summary>
    public static class TerrainSplineDocumentReader
    {
        public const string TerrainSplineTypeName = "TerrainSplineComponent";
        public const string SplineTypeName = "SplineComponent";
        public const string TerrainTypeName = "TerrainComponent";

        /// <summary>レベル内の地形 Entity(アセット id + ワールド平行移動)。</summary>
        public readonly record struct TerrainRef(EntityId Entity, AssetId Terrain, Vector3 Translation);

        public static void Read(EntityAsset level, List<TerrainSplineSource> splines, List<TerrainRef> terrains)
        {
            int order = 0;
            foreach (Entity root in level.Entities)
            {
                Visit(root, TerrainEntityTransform.Identity, splines, terrains, ref order);
            }
        }

        private static void Visit(Entity entity, in TerrainEntityTransform parent, List<TerrainSplineSource> splines, List<TerrainRef> terrains, ref int order)
        {
            TerrainEntityTransform world = parent;
            if (TryReadLocal(entity, out TerrainEntityTransform local))
            {
                world = parent.Compose(local);
            }
            ComponentInstance? splineComponent = null;
            foreach (ComponentInstance component in entity.Components)
            {
                if (string.Equals(component.Type.Name, SplineTypeName, StringComparison.Ordinal))
                {
                    splineComponent = component;
                    break;
                }
            }
            foreach (ComponentInstance component in entity.Components)
            {
                if (string.Equals(component.Type.Name, TerrainTypeName, StringComparison.Ordinal))
                {
                    if (component.Values.Field("_terrain") is ScalarValue scalar && AssetId.TryParse(scalar.Boxed?.ToString(), out AssetId terrainId) && terrainId.IsValid)
                    {
                        terrains.Add(new TerrainRef(entity.Id, terrainId, world.T));
                    }
                    continue;
                }
                if (!string.Equals(component.Type.Name, TerrainSplineTypeName, StringComparison.Ordinal) || splineComponent == null)
                {
                    continue;
                }
                splines.Add(ReadSource(entity, component, splineComponent, world, order++));
            }
            foreach (Entity child in entity.Children)
            {
                Visit(child, world, splines, terrains, ref order);
            }
        }

        private static TerrainSplineSource ReadSource(Entity entity, ComponentInstance terrainSpline, ComponentInstance spline, in TerrainEntityTransform world, int order)
        {
            StructValue v = terrainSpline.Values;
            var points = new List<SplineControlPoint>();
            if (spline.Values.Field("_points") is ArrayValue array)
            {
                foreach (PropertyValue item in array.Items)
                {
                    if (item is not StructValue pv)
                    {
                        continue;
                    }
                    points.Add(new SplineControlPoint
                    {
                        Position = ReadVector3(pv.Field("position"), Vector3.Zero),
                        ArriveTangent = ReadVector3(pv.Field("arriveTangent"), Vector3.Zero),
                        LeaveTangent = ReadVector3(pv.Field("leaveTangent"), Vector3.Zero),
                        Kind = (SplinePointKind)Math.Clamp(ReadInt(pv.Field("type"), 0), 0, 4),
                    });
                }
            }
            return new TerrainSplineSource
            {
                Tag = TerrainSplineSync.TagOf(entity.Id.Value, terrainSpline.Id.Value),
                Kind = (TerrainSplineKind)Math.Clamp(ReadInt(v.Field("_kind"), 1), 0, 2),
                HalfWidth = ReadFloat(v.Field("_halfWidth"), 3.0f),
                Shoulder = ReadFloat(v.Field("_shoulder"), 2.0f),
                EmbankmentDrop = ReadFloat(v.Field("_embankmentDrop"), 0.0f),
                Depth = ReadFloat(v.Field("_depth"), 1.0f),
                BankHeight = ReadFloat(v.Field("_bankHeight"), 0.5f),
                MaterialId = (int)ReadInt(v.Field("_materialId"), 255),
                Blend = (int)ReadInt(v.Field("_blend"), 0),
                Priority = (int)ReadInt(v.Field("_priority"), 0),
                AffectHeight = ReadBool(v.Field("_affectHeight"), true),
                SampleSpacing = ReadFloat(v.Field("_sampleSpacing"), 1.0f),
                FollowTerrain = ReadBool(v.Field("_followTerrain"), true),
                PointWidthScales = ReadFloats(v.Field("_pointWidthScale")),
                Closed = ReadBool(spline.Values.Field("_closedLoop"), false),
                Points = points,
                World = world,
                Order = order,
            };
        }

        internal static bool TryReadLocal(Entity entity, out TerrainEntityTransform local)
        {
            foreach (ComponentInstance component in entity.Components)
            {
                if (!component.IsTransform)
                {
                    continue;
                }
                StructValue values = component.Values;
                Vector3 t = ReadVector3(values.Field("_translation"), Vector3.Zero);
                Quaternion r = ReadQuaternion(values.Field("_rotation"));
                Vector3 s = ReadVector3(values.Field("_scale"), Vector3.One);
                local = new TerrainEntityTransform(t, r, s);
                return true;
            }
            local = TerrainEntityTransform.Identity;
            return false;
        }

        internal static Vector3 ReadVector3(PropertyValue? value, Vector3 fallback)
        {
            if (value is not StructValue sv)
            {
                return fallback;
            }
            return new Vector3(ReadFloat(sv.Field("_x"), fallback.X), ReadFloat(sv.Field("_y"), fallback.Y), ReadFloat(sv.Field("_z"), fallback.Z));
        }

        internal static Quaternion ReadQuaternion(PropertyValue? value)
        {
            if (value is not StructValue sv)
            {
                return Quaternion.Identity;
            }
            var q = new Quaternion(ReadFloat(sv.Field("_x"), 0f), ReadFloat(sv.Field("_y"), 0f), ReadFloat(sv.Field("_z"), 0f), ReadFloat(sv.Field("_w"), 1f));
            return q.Length() > 1e-6f ? q.Normalized() : Quaternion.Identity;
        }

        internal static float ReadFloat(PropertyValue? value, float fallback) =>
            value is ScalarValue s && s.Boxed != null ? (float)s.AsDouble() : fallback;

        internal static IReadOnlyList<float> ReadFloats(PropertyValue? value)
        {
            if (value is not ArrayValue array)
            {
                return Array.Empty<float>();
            }
            var result = new List<float>(array.Items.Count);
            foreach (PropertyValue item in array.Items)
            {
                result.Add(ReadFloat(item, 1.0f));
            }
            return result;
        }

        internal static long ReadInt(PropertyValue? value, long fallback) => value switch
        {
            EnumValue e => e.Underlying,
            ScalarValue s when s.Boxed != null => s.AsInt(),
            _ => fallback,
        };

        internal static bool ReadBool(PropertyValue? value, bool fallback) =>
            value is ScalarValue s && s.Boxed is bool b ? b : fallback;
    }
}
