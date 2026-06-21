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
                new ZnEnum
                {
                    Id = "LightUnits",
                    Name = "LightUnits",
                    Entries = new[]
                    {
                        new ZnEnumEntry { Name = "Unitless", Value = 0 },
                        new ZnEnumEntry { Name = "Candelas", Value = 1 },
                        new ZnEnumEntry { Name = "Lumens", Value = 2 },
                    },
                },
                new ZnEnum
                {
                    Id = "CameraProjectionMode",
                    Name = "CameraProjectionMode",
                    Entries = new[]
                    {
                        new ZnEnumEntry { Name = "Perspective", Value = 0 },
                        new ZnEnumEntry { Name = "Orthographic", Value = 1 },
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

                // ライト系(SceneComponent 継承)。
                new ZnClass
                {
                    Id = "LightComponent",
                    Name = "LightComponent",
                    BaseId = "SceneComponent",
                    Fields = new[]
                    {
                        new Property
                        {
                            Name = "Intensity", Category = "Light", Type = ZnTypeRef.Float,
                            Meta = new Dictionary<string, string> { ["ClampMin"] = "0", ["UIMax"] = "20" },
                        },
                        new Property { Name = "LightColor", DisplayName = "Light Color", Category = "Light", Type = ZnTypeRef.Struct("LinearColor") },
                        new Property { Name = "bCastShadows", DisplayName = "Cast Shadows", Category = "Light", Type = ZnTypeRef.Bool },
                        new Property
                        {
                            Name = "Temperature", Category = "Light", Type = ZnTypeRef.Float,
                            Meta = new Dictionary<string, string> { ["ClampMin"] = "1700", ["ClampMax"] = "12000" },
                        },
                        new Property { Name = "bUseTemperature", DisplayName = "Use Temperature", Category = "Light", Type = ZnTypeRef.Bool },
                    },
                },
                new ZnClass
                {
                    Id = "PointLightComponent",
                    Name = "PointLightComponent",
                    BaseId = "LightComponent",
                    Fields = new[]
                    {
                        new Property
                        {
                            Name = "AttenuationRadius", DisplayName = "Attenuation Radius", Category = "Light",
                            Type = ZnTypeRef.Float, Meta = new Dictionary<string, string> { ["ClampMin"] = "0" },
                        },
                        new Property
                        {
                            Name = "SourceRadius", DisplayName = "Source Radius", Category = "Light",
                            Type = ZnTypeRef.Float, Meta = new Dictionary<string, string> { ["ClampMin"] = "0" },
                        },
                        new Property { Name = "IntensityUnits", DisplayName = "Intensity Units", Category = "Light", Type = ZnTypeRef.Enum("LightUnits") },
                    },
                },
                new ZnClass
                {
                    Id = "DirectionalLightComponent",
                    Name = "DirectionalLightComponent",
                    BaseId = "LightComponent",
                    Fields = new[]
                    {
                        new Property { Name = "bAtmosphereSunLight", DisplayName = "Atmosphere Sun Light", Category = "Light", Type = ZnTypeRef.Bool },
                        new Property
                        {
                            Name = "DynamicShadowDistance", DisplayName = "Dynamic Shadow Distance", Category = "Cascaded Shadow Maps",
                            Type = ZnTypeRef.Float, Meta = new Dictionary<string, string> { ["ClampMin"] = "0" },
                        },
                        new Property
                        {
                            Name = "DynamicShadowCascades", DisplayName = "Dynamic Shadow Cascades", Category = "Cascaded Shadow Maps",
                            Type = ZnTypeRef.Int, Meta = new Dictionary<string, string> { ["ClampMin"] = "0", ["ClampMax"] = "4" },
                        },
                    },
                },
                // カメラ(SceneComponent 継承)。
                new ZnClass
                {
                    Id = "CameraComponent",
                    Name = "CameraComponent",
                    BaseId = "SceneComponent",
                    Fields = new[]
                    {
                        new Property
                        {
                            Name = "FieldOfView", DisplayName = "Field Of View", Category = "Camera",
                            Type = ZnTypeRef.Float, Meta = new Dictionary<string, string> { ["ClampMin"] = "5", ["ClampMax"] = "170" },
                        },
                        new Property
                        {
                            Name = "AspectRatio", DisplayName = "Aspect Ratio", Category = "Camera",
                            Type = ZnTypeRef.Float, Meta = new Dictionary<string, string> { ["ClampMin"] = "0.1" },
                        },
                        new Property { Name = "bConstrainAspectRatio", DisplayName = "Constrain Aspect Ratio", Category = "Camera", Type = ZnTypeRef.Bool },
                        new Property { Name = "ProjectionMode", DisplayName = "Projection Mode", Category = "Camera", Type = ZnTypeRef.Enum("CameraProjectionMode") },
                    },
                },
            };

            return new TypeRegistry("mock-1", types);
        }

        private static readonly IReadOnlyDictionary<string, string> Range01 =
            new Dictionary<string, string> { ["UIMin"] = "0", ["UIMax"] = "1" };
    }
}
