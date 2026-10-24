using System;
using System.Collections.Generic;
using System.Linq;
using Xunit;
using ZenEditor.Core.Assets;
using ZenEditor.Mathematics;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Entities;
using ZenEditor.Terrain;

namespace ZenEditor.Tests
{
    /// <summary>
    /// レベルの TerrainSplineComponent → TerrainAsset.Splines の写し(Docs/Design/ProceduralLandscape.md §13.2)。
    /// 生成物の差し替え(手置きは残す)・種類ごとの層と LayerId・川の高さ/法肩の換算・範囲外の除外・無変更なら false・文書読み。
    /// </summary>
    public sealed class TerrainSplineSyncTests
    {
        private static TerrainAsset NewTerrain(int samples = 257)
        {
            var terrain = new TerrainAsset { SourceWidth = samples, SourceHeight = samples, OriginX = 100.0f, OriginY = 10.0f, OriginZ = -50.0f };
            terrain.SetAssetId(AssetId.New());
            return terrain;
        }

        private static SplineControlPoint P(float x, float y, float z) =>
            new() { Position = new Vector3(x, y, z), Kind = SplinePointKind.Linear };

        private static TerrainSplineSource Road(string tag, params SplineControlPoint[] points) => new()
        {
            Tag = tag, Kind = TerrainSplineKind.Road, HalfWidth = 3.0f, Shoulder = 2.0f, MaterialId = 7, SampleSpacing = 1.0f, Points = points,
            FollowTerrain = false,
        };

        [Fact]
        public void Apply_WritesRoadInTerrainFrameAndBindsRoadLayer()
        {
            TerrainAsset terrain = NewTerrain();
            // 地形 Entity は (1000, 0, 0) に置かれ、原点は (100, 10, −50)。スプラインの Entity は (1120, 30, 10)。
            var source = new TerrainSplineSource
            {
                Tag = "spline:1/2", Kind = TerrainSplineKind.Road, HalfWidth = 3.0f, Shoulder = 2.0f, MaterialId = 7, SampleSpacing = 1.0f,
                Points = new[] { P(0, 0, 0), P(4, 0, 0) }, FollowTerrain = false,
                World = new TerrainEntityTransform(new Vector3(1120, 30, 10), Quaternion.Identity, Vector3.One),
            };

            Assert.True(TerrainSplineSync.Apply(terrain, new Vector3(1000, 0, 0), new[] { source }));

            TerrainEditLayer layer = Assert.Single(terrain.EditLayers);
            Assert.Equal(TerrainEditLayerKind.Splines, layer.Kind);
            Assert.Equal(TerrainSplineSync.RoadLayerName, layer.Name);
            Assert.True(layer.Locked);
            TerrainSpline spline = Assert.Single(terrain.Splines);
            Assert.Equal(TerrainSplineKind.Road, spline.Kind);
            Assert.Equal(layer.Id, spline.LayerId);
            Assert.Equal(TerrainPatchBlend.Alpha, spline.Blend);
            Assert.Equal(7, spline.MaterialId);
            Assert.Equal("spline:1/2", spline.Tag);
            Assert.True(spline.IsComponentGenerated);
            Assert.Equal(5, spline.Points.Count); // 4 m / 1 m + 終点
            TerrainSplinePoint first = spline.Points[0], last = spline.Points[^1];
            Assert.Equal(20.0f, first.X, 3);   // 1120 − 1000 − 100
            Assert.Equal(60.0f, first.Z, 3);   // 10 − 0 − (−50)
            Assert.Equal(20.0f, first.Height, 3); // 30 − 0 − 10
            Assert.Equal(24.0f, last.X, 3);
            Assert.Equal(3.0f, first.HalfWidth, 3);
            Assert.Equal(2.0f, first.Shoulder, 3);
            Assert.Equal(0.0f, first.EmbankmentDrop, 3);
        }

        [Fact]
        public void Apply_River_CarvesDepthWithBankAndMinBlend()
        {
            TerrainAsset terrain = NewTerrain();
            var river = new TerrainSplineSource
            {
                Tag = "spline:3/4", Kind = TerrainSplineKind.Water, HalfWidth = 4.0f, Shoulder = 3.0f, Depth = 1.5f, BankHeight = 0.5f,
                Points = new[] { P(0, 20, 0), P(10, 20, 0) }, SampleSpacing = 5.0f, FollowTerrain = false,
            };
            terrain.OriginX = terrain.OriginY = terrain.OriginZ = 0.0f;

            Assert.True(TerrainSplineSync.Apply(terrain, Vector3.Zero, new[] { river }));

            TerrainSpline spline = Assert.Single(terrain.Splines);
            Assert.Equal(TerrainSplineKind.Water, spline.Kind);
            Assert.Equal(TerrainPatchBlend.Min, spline.Blend);
            Assert.False(spline.FollowTerrain);
            Assert.Equal(TerrainSplineSync.RiverLayerName, Assert.Single(terrain.EditLayers).Name);
            Assert.All(spline.Points, p =>
            {
                Assert.Equal(18.5f, p.Height, 3);        // 水面 20 − 深さ 1.5 = 川底
                Assert.Equal(2.0f, p.EmbankmentDrop, 3); // 法肩の外縁 = 川底 + 1.5 + 0.5 = 水面 + 土手
            });
        }

        [Fact]
        public void Apply_ReplacesGeneratedKeepsHandPlaced_AndReturnsFalseWhenUnchanged()
        {
            TerrainAsset terrain = NewTerrain();
            terrain.OriginX = terrain.OriginY = terrain.OriginZ = 0.0f;
            var hand = new TerrainSpline { Kind = TerrainSplineKind.Generic, Tag = string.Empty };
            hand.Points.Add(new TerrainSplinePoint { X = 1, Z = 1, Height = 5 });
            terrain.Splines.Add(hand);
            var stale = new TerrainSpline { Kind = TerrainSplineKind.Road, Tag = "spline:9/9" };
            stale.Points.Add(new TerrainSplinePoint { X = 2, Z = 2 });
            terrain.Splines.Add(stale);

            TerrainSplineSource road = Road("spline:1/2", P(0, 0, 0), P(2, 0, 0));
            Assert.True(TerrainSplineSync.Apply(terrain, Vector3.Zero, new[] { road }));
            Assert.Equal(2, terrain.Splines.Count);
            Assert.Same(hand, terrain.Splines[0]);          // 手置きは残る(位置も)
            Assert.Equal("spline:1/2", terrain.Splines[1].Tag); // 古い生成物(消えたコンポーネント)は消える

            // 同じ入力 → 何も変えない(文書の編集ごとに呼ばれるので dirty にしない)。
            TerrainSpline generated = terrain.Splines[1];
            Assert.False(TerrainSplineSync.Apply(terrain, Vector3.Zero, new[] { road }));
            Assert.Same(hand, terrain.Splines[0]);
            Assert.Equal(generated.Points.Count, terrain.Splines[1].Points.Count);

            // コンポーネントが無くなった → 生成物だけ消える。
            Assert.True(TerrainSplineSync.Apply(terrain, Vector3.Zero, Array.Empty<TerrainSplineSource>()));
            Assert.Same(hand, Assert.Single(terrain.Splines));
            Assert.Single(terrain.EditLayers); // 層は残す(空でも害はない。手で消せる)
        }

        [Fact]
        public void Apply_SkipsSplinesOutsideTerrainExtent_AndReusesExistingLayer()
        {
            TerrainAsset terrain = NewTerrain(257); // 128 m 四方
            terrain.OriginX = terrain.OriginY = terrain.OriginZ = 0.0f;
            TerrainEditLayer existing = terrain.AddGeneratedLayer(TerrainEditLayerKind.Splines, TerrainSplineSync.RoadLayerName)!;
            TerrainSplineSource inside = Road("spline:1/1", P(10, 0, 10), P(20, 0, 10));
            TerrainSplineSource outside = Road("spline:2/2", P(500, 0, 500), P(520, 0, 500));
            // 帯の幅ぶんは食い込む: x = −4 の道(半幅 3 + 法肩 2 = 5 m 届く)は入る。
            TerrainSplineSource touching = Road("spline:3/3", P(-4, 0, 10), P(-4, 0, 20));

            Assert.True(TerrainSplineSync.Apply(terrain, Vector3.Zero, new[] { inside, outside, touching }));

            Assert.Equal(new[] { "spline:1/1", "spline:3/3" }, terrain.Splines.Select(s => s.Tag).ToArray());
            Assert.Same(existing, Assert.Single(terrain.EditLayers));
            Assert.All(terrain.Splines, s => Assert.Equal(existing.Id, s.LayerId));
        }

        [Fact]
        public void Apply_FollowTerrain_WritesHeightOffsetAndPerPointWidth()
        {
            TerrainAsset terrain = NewTerrain();
            terrain.OriginX = terrain.OriginY = terrain.OriginZ = 0.0f;
            var river = new TerrainSplineSource
            {
                Tag = "spline:1/1", Kind = TerrainSplineKind.Water, HalfWidth = 4.0f, Depth = 2.0f, BankHeight = 0.5f, SampleSpacing = 2.0f,
                Points = new[] { P(0, 55, 0), P(8, 55, 0) }, FollowTerrain = true, PointWidthScales = new[] { 1.0f, 2.0f },
            };
            Assert.True(TerrainSplineSync.Apply(terrain, Vector3.Zero, new[] { river }));
            TerrainSpline spline = Assert.Single(terrain.Splines);
            Assert.True(spline.FollowTerrain);
            Assert.Equal(5, spline.Points.Count); // 8 m / 2 m + 終点
            Assert.All(spline.Points, p => Assert.Equal(-2.0f, p.Height, 3)); // 曲線の Y(55)は無視され、深さだけ(cooker が地形の高さを足す)
            Assert.Equal(4.0f, spline.Points[0].HalfWidth, 3);   // 幅倍率 1 → 2 を線形補間
            Assert.Equal(6.0f, spline.Points[2].HalfWidth, 3);   // 中点 = 1.5 倍
            Assert.Equal(8.0f, spline.Points[4].HalfWidth, 3);
            Assert.Equal(1.0f, TerrainSplineSync.WidthScaleAt(System.Array.Empty<float>(), 2, false, 0.5f));
            Assert.Equal(1.5f, TerrainSplineSync.WidthScaleAt(new[] { 2.0f }, 2, false, 0.5f), 3); // 無い点は 1
        }

        [Fact]
        public void Apply_AffectHeightOff_PaintsOnly()
        {
            TerrainAsset terrain = NewTerrain();
            terrain.OriginX = terrain.OriginY = terrain.OriginZ = 0.0f;
            var paintOnly = new TerrainSplineSource
            {
                Tag = "spline:1/1", Kind = TerrainSplineKind.Road, AffectHeight = false, MaterialId = 3, EmbankmentDrop = -2.0f,
                Points = new[] { P(0, 40, 0), P(4, 40, 0) }, FollowTerrain = false,
            };
            Assert.True(TerrainSplineSync.Apply(terrain, Vector3.Zero, new[] { paintOnly }));
            TerrainSpline spline = Assert.Single(terrain.Splines);
            Assert.Equal(TerrainPatchBlend.Additive, spline.Blend);
            Assert.All(spline.Points, p => { Assert.Equal(0.0f, p.Height); Assert.Equal(0.0f, p.EmbankmentDrop); });
            Assert.Equal(3, spline.MaterialId);
        }

        [Fact]
        public void DocumentReader_ReadsComponentsTransformsAndTerrains()
        {
            var vector3 = new ZnClass { Id = "Vector3f", Name = "Vector3f" };
            var transformType = new ZnClass { Id = "TransformComponent", Name = "TransformComponent" };
            var splineType = new ZnClass { Id = "SplineComponent", Name = "SplineComponent" };
            var terrainSplineType = new ZnClass { Id = "TerrainSplineComponent", Name = "TerrainSplineComponent" };
            var terrainType = new ZnClass { Id = "TerrainComponent", Name = "TerrainComponent" };
            _ = vector3;

            static StructValue Vec(float x, float y, float z)
            {
                var v = new StructValue();
                v.Fields["_x"] = new ScalarValue(x);
                v.Fields["_y"] = new ScalarValue(y);
                v.Fields["_z"] = new ScalarValue(z);
                return v;
            }
            static ComponentInstance Transform(ZnClass type, ComponentId id, Vector3 t)
            {
                var values = new StructValue();
                values.Fields["_translation"] = Vec(t.X, t.Y, t.Z);
                return new ComponentInstance(type, values, isTransform: true) { Id = id };
            }

            var level = new LevelAsset();
            // 親 (100, 0, 0) → 子 (20, 5, 0) = ワールド (120, 5, 0)。
            var parent = new Entity { Id = new EntityId(1), Name = "Parent" };
            parent.AddComponent(Transform(transformType, new ComponentId(10), new Vector3(100, 0, 0)));
            var child = new Entity { Id = new EntityId(2), Name = "River" };
            child.AddComponent(Transform(transformType, new ComponentId(20), new Vector3(20, 5, 0)));
            var splineValues = new StructValue();
            var points = new ArrayValue();
            foreach ((float x, float z) in new[] { (0.0f, 0.0f), (8.0f, 0.0f) })
            {
                var p = new StructValue();
                p.Fields["position"] = Vec(x, 0, z);
                p.Fields["arriveTangent"] = Vec(0, 0, 0);
                p.Fields["leaveTangent"] = Vec(0, 0, 0);
                p.Fields["type"] = new EnumValue(3); // Linear
                points.Items.Add(p);
            }
            splineValues.Fields["_points"] = points;
            splineValues.Fields["_closedLoop"] = new ScalarValue(false);
            child.AddComponent(new ComponentInstance(splineType, splineValues) { Id = new ComponentId(21) });
            var terrainSplineValues = new StructValue();
            terrainSplineValues.Fields["_kind"] = new EnumValue(2); // River
            terrainSplineValues.Fields["_halfWidth"] = new ScalarValue(6.0f);
            terrainSplineValues.Fields["_depth"] = new ScalarValue(2.0f);
            terrainSplineValues.Fields["_affectHeight"] = new ScalarValue(true);
            terrainSplineValues.Fields["_materialId"] = new ScalarValue(4L);
            var widths = new ArrayValue();
            widths.Items.Add(new ScalarValue(1.0f));
            widths.Items.Add(new ScalarValue(3.0f));
            terrainSplineValues.Fields["_pointWidthScale"] = widths;
            child.AddComponent(new ComponentInstance(terrainSplineType, terrainSplineValues) { Id = new ComponentId(22) });
            parent.Children.Add(child);
            level.Entities.Add(parent);
            var terrainEntity = new Entity { Id = new EntityId(3), Name = "Terrain" };
            terrainEntity.AddComponent(Transform(transformType, new ComponentId(30), new Vector3(50, 1, 2)));
            AssetId terrainId = AssetId.New();
            var terrainValues = new StructValue();
            terrainValues.Fields["_terrain"] = new ScalarValue(terrainId.ToString());
            terrainEntity.AddComponent(new ComponentInstance(terrainType, terrainValues) { Id = new ComponentId(31) });
            level.Entities.Add(terrainEntity);

            var splines = new List<TerrainSplineSource>();
            var terrains = new List<TerrainSplineDocumentReader.TerrainRef>();
            TerrainSplineDocumentReader.Read(level, splines, terrains);

            TerrainSplineSource source = Assert.Single(splines);
            Assert.Equal("spline:2/22", source.Tag);
            Assert.Equal(TerrainSplineKind.Water, source.Kind);
            Assert.Equal(6.0f, source.HalfWidth);
            Assert.Equal(2.0f, source.Depth);
            Assert.Equal(4, source.MaterialId);
            Assert.Equal(2.0f, source.Shoulder); // 既定(文書に無いフィールドは C++ の既定と同じ値)
            Assert.Equal(2, source.Points.Count);
            Assert.Equal(SplinePointKind.Linear, source.Points[1].Kind);
            Assert.True(source.FollowTerrain); // 既定 = 地形に沿う
            Assert.Equal(new[] { 1.0f, 3.0f }, source.PointWidthScales);
            Assert.Equal(120.0f, source.World.T.X, 3);
            Assert.Equal(5.0f, source.World.T.Y, 3);
            TerrainSplineDocumentReader.TerrainRef terrainRef = Assert.Single(terrains);
            Assert.Equal(terrainId, terrainRef.Terrain);
            Assert.Equal(new EntityId(3), terrainRef.Entity);
            Assert.Equal(50.0f, terrainRef.Translation.X, 3);

            // 読んだものをそのまま写す: 地形に沿う(既定)ので Height = −depth(cooker が地形の高さを足す)。幅は 6 × (1 → 3)。
            TerrainAsset terrain = NewTerrain();
            terrain.OriginX = terrain.OriginY = terrain.OriginZ = 0.0f;
            Assert.True(TerrainSplineSync.Apply(terrain, terrainRef.Translation, splines));
            TerrainSpline spline = Assert.Single(terrain.Splines);
            Assert.Equal(70.0f, spline.Points[0].X, 3); // 120 − 50
            Assert.Equal(-2.0f, spline.Points[0].Height, 3);
            Assert.True(spline.FollowTerrain);
            Assert.Equal(6.0f, spline.Points[0].HalfWidth, 3);
            Assert.Equal(18.0f, spline.Points[^1].HalfWidth, 3);
        }
    }
}
