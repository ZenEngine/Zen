using Xunit;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Entities;

namespace ZenEditor.Tests
{
    /// <summary>
    /// <see cref="EntityFactory"/> の既定値補正の検証。スキーマは per-field 既定を持たず
    /// <see cref="DefaultValues"/> は全 float を 0 で合成するため、TransformComponent の
    /// scale=(1,1,1)・rotation=(0,0,0,1)(identity)へ補正されることを固定する。
    /// これが無いと scale=(0,0,0) でメッシュが1点に潰れ、rotation=(0,0,0,0) で回転が退化して描画されない。
    /// </summary>
    public sealed class EntityFactoryTests
    {
        // C++ TransformComponent 相当のミニスキーマ(Vector3f/Quaternion + EntityComponent 派生)。
        private static TypeRegistry BuildSchema()
        {
            var vector3 = new ZnStruct
            {
                Id = "Vector3f",
                Name = "Vector3f",
                Fields = new[]
                {
                    new Property { Name = "_x", Type = ZnTypeRef.Float },
                    new Property { Name = "_y", Type = ZnTypeRef.Float },
                    new Property { Name = "_z", Type = ZnTypeRef.Float },
                },
            };
            var quaternion = new ZnStruct
            {
                Id = "Quaternion",
                Name = "Quaternion",
                Fields = new[]
                {
                    new Property { Name = "_x", Type = ZnTypeRef.Float },
                    new Property { Name = "_y", Type = ZnTypeRef.Float },
                    new Property { Name = "_z", Type = ZnTypeRef.Float },
                    new Property { Name = "_w", Type = ZnTypeRef.Float },
                },
            };
            var entityComponent = new ZnClass
            {
                Id = "EntityComponent",
                Name = "EntityComponent",
                Fields = System.Array.Empty<Property>(),
            };
            var transform = new ZnClass
            {
                Id = "TransformComponent",
                Name = "TransformComponent",
                BaseId = "EntityComponent",
                Fields = new[]
                {
                    new Property { Name = "_translation", Type = ZnTypeRef.Struct("Vector3f") },
                    // スキーマ由来の per-field 既定(C++ 初期化子相当)。DefaultValues がこれを使う。
                    new Property { Name = "_rotation", Type = ZnTypeRef.Struct("Quaternion"),
                        Default = Vec(("_x", 0), ("_y", 0), ("_z", 0), ("_w", 1)) },
                    new Property { Name = "_scale", Type = ZnTypeRef.Struct("Vector3f"),
                        Default = Vec(("_x", 1), ("_y", 1), ("_z", 1)) },
                },
            };
            return new TypeRegistry("test", new ZnType[] { vector3, quaternion, entityComponent, transform });
        }

        // struct 既定値(サブフィールド名→値)を作る補助。
        private static StructValue Vec(params (string Name, double Value)[] fields)
        {
            var sv = new StructValue();
            foreach ((string name, double value) in fields)
            {
                sv.Fields[name] = new ScalarValue(value);
            }
            return sv;
        }

        [Fact]
        public void CreateComponent_Transform_HasIdentityScaleAndRotation()
        {
            var factory = new EntityFactory(BuildSchema());

            ComponentInstance? component = factory.CreateComponent("TransformComponent");

            Assert.NotNull(component);
            Assert.True(component!.IsTransform);

            var scale = (StructValue)component.Values.Field("_scale")!;
            Assert.Equal(1f, ((ScalarValue)scale.Field("_x")!).AsDouble());
            Assert.Equal(1f, ((ScalarValue)scale.Field("_y")!).AsDouble());
            Assert.Equal(1f, ((ScalarValue)scale.Field("_z")!).AsDouble());

            var rotation = (StructValue)component.Values.Field("_rotation")!;
            Assert.Equal(0f, ((ScalarValue)rotation.Field("_x")!).AsDouble());
            Assert.Equal(0f, ((ScalarValue)rotation.Field("_y")!).AsDouble());
            Assert.Equal(0f, ((ScalarValue)rotation.Field("_z")!).AsDouble());
            Assert.Equal(1f, ((ScalarValue)rotation.Field("_w")!).AsDouble());
        }

        // 派生クラスのコンストラクタが基底の初期化子を書き換える(DirectionalLightComponent::_intensity=100000)場合、
        // SchemaDump の "inheritedDefaults" が新規作成値に効くこと。最派生が勝ち、無関係のフィールドは基底既定のまま。
        [Fact]
        public void CreateComponent_UsesInheritedDefaultOverrides_MostDerivedWins()
        {
            var entityComponent = new ZnClass { Id = "EntityComponent", Name = "EntityComponent", Fields = System.Array.Empty<Property>() };
            var light = new ZnClass
            {
                Id = "LightComponent", Name = "LightComponent", BaseId = "EntityComponent",
                Fields = new[]
                {
                    new Property { Name = "_intensity", Type = ZnTypeRef.Float, Default = new ScalarValue(1.0) },
                    new Property { Name = "_castShadows", Type = ZnTypeRef.Bool, Default = new ScalarValue(true) },
                },
            };
            var directional = new ZnClass
            {
                Id = "DirectionalLightComponent", Name = "DirectionalLightComponent", BaseId = "LightComponent",
                Fields = System.Array.Empty<Property>(),
                InheritedDefaults = new[] { new Property { Name = "_intensity", Type = ZnTypeRef.Float, Default = new ScalarValue(100000.0) } },
            };
            var special = new ZnClass
            {
                Id = "SpecialSunComponent", Name = "SpecialSunComponent", BaseId = "DirectionalLightComponent",
                Fields = System.Array.Empty<Property>(),
                InheritedDefaults = new[] { new Property { Name = "_intensity", Type = ZnTypeRef.Float, Default = new ScalarValue(5.0) } },
            };
            var factory = new EntityFactory(new TypeRegistry("test", new ZnType[] { entityComponent, light, directional, special }));

            ComponentInstance? sun = factory.CreateComponent("DirectionalLightComponent");
            Assert.NotNull(sun);
            Assert.Equal(100000.0, ((ScalarValue)sun!.Values.Field("_intensity")!).AsDouble());
            Assert.True(((ScalarValue)sun.Values.Field("_castShadows")!).AsBool());

            ComponentInstance? baseLight = factory.CreateComponent("LightComponent");
            Assert.Equal(1.0, ((ScalarValue)baseLight!.Values.Field("_intensity")!).AsDouble());

            ComponentInstance? specialSun = factory.CreateComponent("SpecialSunComponent");
            Assert.Equal(5.0, ((ScalarValue)specialSun!.Values.Field("_intensity")!).AsDouble());
        }

        // AddComponentMenu は opt-in: 持つ型だけが追加候補。基底(無印)・abstract(constructible=false)は出ない。
        // 並びはメニューパス順。候補が 1 つも無いスキーマ(モック)では従来どおり全 EntityComponent 派生。
        [Fact]
        public void ComponentTypeNames_OnlyAddComponentMenuTypes_SortedByMenuPath()
        {
            var entityComponent = new ZnClass { Id = "EntityComponent", Name = "EntityComponent", Fields = System.Array.Empty<Property>() };
            var light = new ZnClass { Id = "LightComponent", Name = "LightComponent", BaseId = "EntityComponent", Fields = System.Array.Empty<Property>() };
            var point = new ZnClass
            {
                Id = "PointLightComponent", Name = "PointLightComponent", BaseId = "LightComponent",
                Fields = System.Array.Empty<Property>(), AddComponentMenu = "Rendering/Light/Point Light",
            };
            var effectBase = new ZnClass
            {
                Id = "PostProcessEffectComponent", Name = "PostProcessEffectComponent", BaseId = "EntityComponent",
                Fields = System.Array.Empty<Property>(), Constructible = false,
            };
            var bloom = new ZnClass
            {
                Id = "BloomEffect", Name = "BloomEffect", BaseId = "PostProcessEffectComponent",
                Fields = System.Array.Empty<Property>(), AddComponentMenu = "Rendering/Post Process/Bloom",
            };
            var box = new ZnClass
            {
                Id = "BoxColliderComponent", Name = "BoxColliderComponent", BaseId = "EntityComponent",
                Fields = System.Array.Empty<Property>(), AddComponentMenu = "Physics/Box Collider",
            };
            var notAComponent = new ZnClass
            {
                Id = "Helper", Name = "Helper", Fields = System.Array.Empty<Property>(), AddComponentMenu = "Misc/Helper",
            };
            var factory = new EntityFactory(new TypeRegistry("test",
                new ZnType[] { entityComponent, light, point, effectBase, bloom, box, notAComponent }));

            Assert.Equal(new[] { "BoxColliderComponent", "PointLightComponent", "BloomEffect" }, factory.ComponentTypeNames());
            Assert.Equal("Rendering/Post Process/Bloom", factory.ComponentMenuPath("BloomEffect"));
            Assert.Equal("LightComponent", factory.ComponentMenuPath("LightComponent")); // 無印は型名にフォールバック

            // メニュー指定がまったく無いスキーマ: 全 EntityComponent 派生(名前順)。
            var plain = new EntityFactory(new TypeRegistry("test", new ZnType[] { entityComponent, light, effectBase }));
            Assert.Equal(new[] { "LightComponent", "PostProcessEffectComponent" }, plain.ComponentTypeNames());
        }
    }
}
