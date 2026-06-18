using System.Collections.Generic;

namespace ZenEditor.Reflection.Mock
{
    /// <summary>
    /// エンジン未接続でも Details パネルを開発するための代表スキーマ。
    /// UStaticMeshComponent 風のクラス階層(SceneComponent ← StaticMeshComponent)に、
    /// bool/int/float/enum/struct/array と C++ 風 enum・Vector3 struct を含める。
    /// </summary>
    public sealed class MockSchemaProvider : ISchemaProvider
    {
        public TypeRegistry GetSchema() => Build();

        public static TypeRegistry Build()
        {
            var types = new List<ZnType>
            {
                // C++ 側にしか存在しない enum を、項目データだけで表す例。
                new ZnEnum
                {
                    Id = "ComponentMobility",
                    Name = "ComponentMobility",
                    Entries = new[]
                    {
                        new ZnEnumEntry { Name = "Static", Value = 0 },
                        new ZnEnumEntry { Name = "Stationary", Value = 1 },
                        new ZnEnumEntry { Name = "Movable", Value = 2 },
                    },
                },

                // Vector3 / Color は専用 TypeKind にせず struct で表す(エディタ側はレジストリで識別)。
                new ZnStruct
                {
                    Id = "Vector3",
                    Name = "Vector3",
                    Fields = new[]
                    {
                        new Property { Name = "X", Type = ZnTypeRef.Float },
                        new Property { Name = "Y", Type = ZnTypeRef.Float },
                        new Property { Name = "Z", Type = ZnTypeRef.Float },
                    },
                },
                new ZnStruct
                {
                    Id = "Color",
                    Name = "Color",
                    Fields = new[]
                    {
                        new Property { Name = "R", Type = ZnTypeRef.Float, Meta = Range01 },
                        new Property { Name = "G", Type = ZnTypeRef.Float, Meta = Range01 },
                        new Property { Name = "B", Type = ZnTypeRef.Float, Meta = Range01 },
                        new Property { Name = "A", Type = ZnTypeRef.Float, Meta = Range01 },
                    },
                },

                // 基底クラス。
                new ZnClass
                {
                    Id = "SceneComponent",
                    Name = "SceneComponent",
                    Fields = new[]
                    {
                        new Property { Name = "RelativeLocation", Category = "Transform", Type = ZnTypeRef.Struct("Vector3") },
                        new Property { Name = "Mobility", Category = "Transform", Type = ZnTypeRef.Enum("ComponentMobility") },
                        new Property { Name = "bVisible", DisplayName = "Visible", Category = "Rendering", Type = ZnTypeRef.Bool },
                    },
                },

                // 派生クラス(継承で SceneComponent のフィールドも引き継ぐ)。
                new ZnClass
                {
                    Id = "StaticMeshComponent",
                    Name = "StaticMeshComponent",
                    BaseId = "SceneComponent",
                    Fields = new[]
                    {
                        new Property { Name = "bCastShadow", DisplayName = "Cast Shadow", Category = "Lighting", Type = ZnTypeRef.Bool },
                        new Property
                        {
                            Name = "BoundsScale", Category = "Rendering", Type = ZnTypeRef.Float,
                            Meta = new Dictionary<string, string> { ["ClampMin"] = "0", ["UIMax"] = "10" },
                        },
                        new Property
                        {
                            Name = "OverriddenLightMapRes", DisplayName = "Overridden Light Map Res",
                            Category = "Lighting", Type = ZnTypeRef.Int,
                            Meta = new Dictionary<string, string> { ["ClampMin"] = "4" },
                        },
                        new Property
                        {
                            Name = "OverlayColor", DisplayName = "Overlay Color", Category = "Rendering",
                            Type = ZnTypeRef.Struct("Color"),
                        },
                        new Property
                        {
                            Name = "ComponentTags", DisplayName = "Tags", Category = "Tags",
                            Type = ZnTypeRef.Array(ZnTypeRef.Name),
                        },
                    },
                },
            };

            return new TypeRegistry("mock-1", types);
        }

        private static readonly IReadOnlyDictionary<string, string> Range01 =
            new Dictionary<string, string> { ["UIMin"] = "0", ["UIMax"] = "1" };
    }
}
