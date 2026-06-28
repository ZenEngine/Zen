using System;
using System.Collections.Generic;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.Reflection;

namespace ZenEditor.App.Scene
{
    /// <summary>
    /// エンジン未接続時の実務レベルなテストシーン。各エンティティに実プロパティ(<see cref="PropertyDocument"/>)を
    /// 持たせ、Outliner 選択 → Details 表示の通しを検証できるようにする。値はインデックス由来で
    /// 決定的にばらつかせ、複数選択時に「複数の値」を確認できるようにしている。
    /// </summary>
    public sealed class MockSceneDataSource : IOutlinerDataSource
    {
        private readonly TypeRegistry _registry;
        private readonly WorldAsset _world;

        public MockSceneDataSource(TypeRegistry registry)
        {
            _registry = registry;
            _world = BuildScene();
        }

        public event System.Action? Changed { add { } remove { } }

        public WorldAsset? Level => _world;

        public void SetSelectedEntities(IReadOnlyList<Entity> entities) { }

        public bool CanReparent(Entity entity, Entity? newParent) => true;

        public void Reparent(Entity entity, Entity? newParent, int index) =>
            _world.MoveEntity(entity, newParent, index);

        public void DeleteEntities(IReadOnlyList<Entity> entities)
        {
            foreach (Entity entity in entities)
            {
                _world.RemoveEntity(entity);
            }
        }

        // ===== シーン構築 =====

        private WorldAsset BuildScene()
        {
            var lighting = Folder("Lighting",
                Actor("Directional Light", "DirectionalLightComponent", 0),
                Actor("Sky Light", "LightComponent", 1),
                Actor("Point Light 01", "PointLightComponent", 2),
                Actor("Point Light 02", "PointLightComponent", 3),
                Actor("Point Light 03", "PointLightComponent", 4),
                Actor("Post Process Volume", "SceneComponent", 5));

            var characters = Folder("Characters", Actor("Hero", "StaticMeshComponent", 10));
            for (int i = 1; i <= 8; i++)
            {
                characters.Children.Add(Actor($"Enemy_{i:00}", "StaticMeshComponent", 10 + i));
            }

            var cameras = Folder("Cameras",
                Actor("Main Camera", "CameraComponent", 30),
                Actor("Cutscene Camera", "CameraComponent", 31));

            var props = Folder("Props");
            for (int i = 1; i <= 20; i++)
            {
                props.Children.Add(Actor($"Crate_{i:00}", "StaticMeshComponent", 40 + i));
            }
            for (int i = 1; i <= 10; i++)
            {
                props.Children.Add(Actor($"Barrel_{i:00}", "StaticMeshComponent", 70 + i));
            }

            var world = new WorldAsset { Name = "Level" };
            world.Entities.Add(lighting);
            world.Entities.Add(Actor("Player Start", "SceneComponent", 6));
            world.Entities.Add(Actor("Floor", "StaticMeshComponent", 7));
            world.Entities.Add(characters);
            world.Entities.Add(cameras);
            world.Entities.Add(props);
            return world;
        }

        private static Entity Folder(string name, params Entity[] children) =>
            new(name, children) { TypeLabel = "Folder" };

        /// <summary>エンティティ 1 体: クラスから既定値を作り、index でばらつかせてペイロードに載せる。</summary>
        private Entity Actor(string name, string className, int seed)
        {
            var entity = new Entity { Name = name, TypeLabel = className };
            ZnClass? cls = _registry.FindClass(className);
            if (cls != null)
            {
                StructValue doc = DefaultValues.ForClass(_registry, cls);
                Populate(doc, className, seed);
                entity.Payload = new PropertyDocument(cls, doc);
            }
            return entity;
        }

        /// <summary>決定的にプロパティ値をばらつかせる。</summary>
        private static void Populate(StructValue doc, string className, int seed)
        {
            var rng = new Random(seed);

            // 共通: Transform / 可視。
            if (doc.Field("RelativeLocation") is StructValue loc)
            {
                loc.Fields["X"] = new ScalarValue(Math.Round(rng.NextDouble() * 1000 - 500, 1));
                loc.Fields["Y"] = new ScalarValue(Math.Round(rng.NextDouble() * 1000 - 500, 1));
                loc.Fields["Z"] = new ScalarValue(Math.Round(rng.NextDouble() * 300, 1));
            }
            doc.Fields["Mobility"] = new EnumValue(rng.Next(0, 3));
            doc.Fields["bVisible"] = new ScalarValue(rng.Next(0, 10) != 0); // たまに非表示

            switch (className)
            {
                case "StaticMeshComponent":
                    doc.Fields["bCastShadow"] = new ScalarValue(rng.Next(0, 2) == 1);
                    doc.Fields["BoundsScale"] = new ScalarValue(Math.Round(0.5 + rng.NextDouble() * 3, 2));
                    doc.Fields["OverriddenLightMapRes"] = new ScalarValue((long)(new[] { 32, 64, 128, 256 }[rng.Next(0, 4)]));
                    SetColor(doc, "OverlayColor", rng);
                    if (doc.Field("ComponentTags") is ArrayValue tags)
                    {
                        string[] pool = { "Player", "Enemy", "Static", "Interactable", "Spawn", "Cover" };
                        int n = rng.Next(0, 3);
                        for (int i = 0; i < n; i++)
                        {
                            tags.Items.Add(new ScalarValue(pool[rng.Next(pool.Length)]));
                        }
                    }
                    break;

                case "LightComponent":
                case "PointLightComponent":
                case "DirectionalLightComponent":
                    doc.Fields["Intensity"] = new ScalarValue(Math.Round(rng.NextDouble() * 10, 2));
                    SetColor(doc, "LightColor", rng);
                    doc.Fields["bCastShadows"] = new ScalarValue(rng.Next(0, 2) == 1);
                    doc.Fields["Temperature"] = new ScalarValue((long)rng.Next(3000, 8000));
                    doc.Fields["bUseTemperature"] = new ScalarValue(rng.Next(0, 2) == 1);
                    if (className == "PointLightComponent")
                    {
                        doc.Fields["AttenuationRadius"] = new ScalarValue(Math.Round(200 + rng.NextDouble() * 800, 0));
                        doc.Fields["SourceRadius"] = new ScalarValue(Math.Round(rng.NextDouble() * 20, 1));
                        doc.Fields["IntensityUnits"] = new EnumValue(rng.Next(0, 3));
                    }
                    else if (className == "DirectionalLightComponent")
                    {
                        doc.Fields["bAtmosphereSunLight"] = new ScalarValue(true);
                        doc.Fields["DynamicShadowDistance"] = new ScalarValue((long)rng.Next(5000, 20000));
                        doc.Fields["DynamicShadowCascades"] = new ScalarValue((long)rng.Next(1, 5));
                    }
                    break;

                case "CameraComponent":
                    doc.Fields["FieldOfView"] = new ScalarValue((long)new[] { 60, 75, 90 }[rng.Next(0, 3)]);
                    doc.Fields["AspectRatio"] = new ScalarValue(Math.Round(16.0 / 9.0, 3));
                    doc.Fields["bConstrainAspectRatio"] = new ScalarValue(rng.Next(0, 2) == 1);
                    doc.Fields["ProjectionMode"] = new EnumValue(rng.Next(0, 2));
                    break;
            }
        }

        private static void SetColor(StructValue doc, string field, Random rng)
        {
            if (doc.Field(field) is StructValue color)
            {
                color.Fields["R"] = new ScalarValue(Math.Round(rng.NextDouble(), 3));
                color.Fields["G"] = new ScalarValue(Math.Round(rng.NextDouble(), 3));
                color.Fields["B"] = new ScalarValue(Math.Round(rng.NextDouble(), 3));
                color.Fields["A"] = new ScalarValue(1.0);
            }
        }
    }
}
