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
    }
}
