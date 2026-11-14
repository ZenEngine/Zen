using System;
using System.Collections.Generic;
using System.Linq;
using Xunit;
using ZenEditor.Core.Assets;
using ZenEditor.Mesh;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Entities;
using ZenEditor.Reflection.Schema;

namespace ZenEditor.Tests
{
    /// <summary>
    /// <see cref="SceneLevelComposer"/>(エディタの Import Into Level と取り込み操作 level.import-scene が共有するレベル組み立て。
    /// Docs/Design/GltfFeatureTests.md §4)の契約: 作成リストが親 → 子の順・子を持たない、strict はコンポーネントを作れないと失敗、
    /// 木への組み直し、標準の環境(太陽の向き)。
    /// </summary>
    public sealed class SceneLevelComposerTests
    {
        private const string FullSchema = """
        { "schemaVersion":1, "types":[
          { "name":"EntityComponent", "id":1, "category":"record", "fields":[] },
          { "name":"TransformComponent", "id":2, "category":"record", "super":"EntityComponent", "fields":[] },
          { "name":"StaticMeshComponent", "id":3, "category":"record", "super":"EntityComponent", "fields":[] },
          { "name":"SkinnedMeshComponent", "id":4, "category":"record", "super":"EntityComponent", "fields":[] },
          { "name":"AnimationComponent", "id":5, "category":"record", "super":"EntityComponent", "fields":[] },
          { "name":"MeshColliderComponent", "id":6, "category":"record", "super":"EntityComponent", "fields":[] },
          { "name":"DirectionalLightComponent", "id":7, "category":"record", "super":"EntityComponent", "fields":[] },
          { "name":"SkyAtmosphereComponent", "id":8, "category":"record", "super":"EntityComponent", "fields":[] },
          { "name":"SkyLightComponent", "id":9, "category":"record", "super":"EntityComponent", "fields":[] }
        ] }
        """;

        // StaticMeshComponent が無い(古い SchemaDump)。
        private const string SchemaWithoutStaticMesh = """
        { "schemaVersion":1, "types":[
          { "name":"EntityComponent", "id":1, "category":"record", "fields":[] },
          { "name":"TransformComponent", "id":2, "category":"record", "super":"EntityComponent", "fields":[] }
        ] }
        """;

        private static EntityFactory Factory(string schema) => new(ReflectionSchemaLoader.LoadFromJson(schema));

        private static FbxSceneManifest TwoNodeManifest() => new()
        {
            Nodes =
            {
                new FbxSceneNode { Name = "A", Geometry = new FbxSceneGeometry { File = "geometry/0000.bin" }, Translation = new[] { 1f, 2f, 3f } },
                new FbxSceneNode { Name = "B", Geometry = new FbxSceneGeometry { File = "geometry/0001.bin" } },
            },
        };

        private static Dictionary<string, AssetId> MeshIds() => new(StringComparer.OrdinalIgnoreCase)
        {
            ["geometry/0000.bin"] = AssetId.New(),
            ["geometry/0001.bin"] = AssetId.New(),
        };

        [Fact]
        public void ComposeScene_ListsParentBeforeChildrenWithoutNesting()
        {
            var warnings = new List<string>();
            List<ComposedEntity> list = SceneLevelComposer.ComposeScene(
                TwoNodeManifest(), "Root", MeshIds(), Factory(FullSchema), new SequentialEntityIdSource(), strict: true, warnings);

            Assert.Equal(3, list.Count);
            Assert.Equal("Root", list[0].Entity.Name);
            Assert.Equal(EntityId.None, list[0].Parent);
            Assert.All(list.Skip(1), item => Assert.Equal(list[0].Entity.Id, item.Parent));
            Assert.Equal(new[] { 0, 1 }, list.Skip(1).Select(item => item.Index));
            // 作成リストの要素は子を持たない(SceneSync は Created 1 件につき対象 1 体だけを Spawn する)。
            Assert.All(list, item => Assert.Empty(item.Entity.Children));
            Assert.All(list.Skip(1), item => Assert.Contains(item.Entity.Components, c => c.Type.Name == "StaticMeshComponent"));
            Assert.Empty(warnings);
            // id は採番元から一意。
            Assert.Equal(list.Count, list.Select(item => item.Entity.Id).Distinct().Count());
            Assert.Equal(list.SelectMany(i => i.Entity.Components).Count(),
                list.SelectMany(i => i.Entity.Components).Select(c => c.Id).Distinct().Count());
        }

        [Fact]
        public void ComposeScene_StrictFailsWhenComponentSchemaIsMissing()
        {
            Assert.Throws<InvalidOperationException>(() => SceneLevelComposer.ComposeScene(
                TwoNodeManifest(), "Root", MeshIds(), Factory(SchemaWithoutStaticMesh), new SequentialEntityIdSource(),
                strict: true, new List<string>()));
        }

        [Fact]
        public void ComposeScene_NonStrictSkipsAndWarns()
        {
            var warnings = new List<string>();
            List<ComposedEntity> list = SceneLevelComposer.ComposeScene(
                TwoNodeManifest(), "Root", MeshIds(), Factory(SchemaWithoutStaticMesh), new SequentialEntityIdSource(),
                strict: false, warnings);
            Assert.Single(list); // ルートだけ
            Assert.NotEmpty(warnings);
        }

        [Fact]
        public void ComposeScene_StrictFailsWhenMeshWasNotImported()
        {
            var meshIds = MeshIds();
            meshIds.Remove("geometry/0001.bin");
            Assert.Throws<InvalidOperationException>(() => SceneLevelComposer.ComposeScene(
                TwoNodeManifest(), "Root", meshIds, Factory(FullSchema), new SequentialEntityIdSource(), strict: true, new List<string>()));
        }

        [Fact]
        public void BuildTree_NestsChildrenAndRejectsChildBeforeParent()
        {
            var ids = new SequentialEntityIdSource();
            EntityFactory factory = Factory(FullSchema);
            List<ComposedEntity> list = SceneLevelComposer.StandardEnvironment(factory, ids)
                .Concat(SceneLevelComposer.ComposeScene(TwoNodeManifest(), "Root", MeshIds(), factory, ids, strict: true, new List<string>()))
                .ToList();
            List<Entity> roots = SceneLevelComposer.BuildTree(list);
            Assert.Equal(4, roots.Count); // 太陽・空・空の環境光・シーンのルート
            Assert.Equal(2, roots.Single(r => r.Name == "Root").Children.Count);

            var reversed = new List<ComposedEntity> { list[^1], list[^3] }; // 子が親より先
            Assert.Throws<InvalidOperationException>(() => SceneLevelComposer.BuildTree(reversed));
        }

        [Fact]
        public void StandardEnvironment_SunComesFromFrontUpperRight()
        {
            List<ComposedEntity> env = SceneLevelComposer.StandardEnvironment(Factory(FullSchema), new SequentialEntityIdSource());
            Entity sun = env.Single(e => e.Entity.Components.Any(c => c.Type.Name == "DirectionalLightComponent")).Entity;
            Assert.Contains(env, e => e.Entity.Components.Any(c => c.Type.Name == "SkyAtmosphereComponent"));
            Assert.Contains(env, e => e.Entity.Components.Any(c => c.Type.Name == "SkyLightComponent"));
            var q = (StructValue)sun.Components.Single(c => c.Type.Name == "TransformComponent").Values.Fields["_rotation"];
            double x = Convert.ToDouble(((ScalarValue)q.Fields["_x"]).Boxed), y = Convert.ToDouble(((ScalarValue)q.Fields["_y"]).Boxed);
            double z = Convert.ToDouble(((ScalarValue)q.Fields["_z"]).Boxed), w = Convert.ToDouble(((ScalarValue)q.Fields["_w"]).Boxed);
            // 進行方向 = q × (0,0,-1)(LightBinder の規約)。下向き・−Z 向き(+Z 側から当たる)・−X 向き(+X 側から当たる)。
            double dx = -(2 * (x * z + y * w)), dy = -(2 * (y * z - x * w)), dz = -(1 - 2 * (x * x + y * y));
            Assert.InRange(Math.Sqrt(dx * dx + dy * dy + dz * dz), 0.999, 1.001);
            Assert.True(dy < -0.6, $"dy={dy}");
            Assert.True(dz < -0.5, $"dz={dz}");
            Assert.True(dx < -0.2, $"dx={dx}");
        }
    }
}
