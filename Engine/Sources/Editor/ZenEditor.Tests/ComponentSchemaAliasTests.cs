using System;
using System.Collections.Generic;
using System.Linq;
using Xunit;
using ZenEditor.Core.Serialization;
using ZenEditor.Prefab;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Schema;

namespace ZenEditor.Tests
{
    /// <summary>
    /// C++ コンポーネントのプロパティリネーム移行窓(ZNPROPERTY(Alias = 旧名) → schema.json の aliases)。
    /// 保存データ(ZTFS bag)と Prefab 上書き(FieldPath)の両経路が旧名を現行名へ解決すること、
    /// 解決できない保存データ(未知フィールド・型変更)が無警告で消えず観測点へ流れることを固定する。
    /// </summary>
    public sealed class ComponentSchemaAliasTests
    {
        // 警告はテストごとの捕捉(SerializationDiagnostics.BeginCapture)で見る = 並列の他テストの警告は混ざらない。
        private static List<string> WarningsFor(SerializationDiagnostics.Capture capture, string needle) =>
            capture.Messages.Where(w => w.Contains(needle, StringComparison.Ordinal)).ToList();

        // 旧スキーマ: MoverComponent { float _speed; Vector3f _origin { _x, _y, _z } }
        private static TypeRegistry BuildOldSchema()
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
            var component = new ZnClass
            {
                Id = "MoverComponent",
                Name = "MoverComponent",
                Fields = new[]
                {
                    new Property { Name = "_speed", Type = ZnTypeRef.Float },
                    new Property { Name = "_origin", Type = ZnTypeRef.Struct("Vector3f") },
                },
            };
            return new TypeRegistry("old", new ZnType[] { vector3, component });
        }

        // 新スキーマ: _speed → _velocity(alias=_speed)、Vector3f._x → _px(alias=_x)。
        private static TypeRegistry BuildNewSchema()
        {
            var vector3 = new ZnStruct
            {
                Id = "Vector3f",
                Name = "Vector3f",
                Fields = new[]
                {
                    new Property { Name = "_px", Type = ZnTypeRef.Float, Aliases = new[] { "_x" } },
                    new Property { Name = "_y", Type = ZnTypeRef.Float },
                    new Property { Name = "_z", Type = ZnTypeRef.Float },
                },
            };
            var component = new ZnClass
            {
                Id = "MoverComponent",
                Name = "MoverComponent",
                Fields = new[]
                {
                    new Property { Name = "_velocity", Type = ZnTypeRef.Float, Aliases = new[] { "_speed" } },
                    new Property { Name = "_origin", Type = ZnTypeRef.Struct("Vector3f") },
                },
            };
            return new TypeRegistry("new", new ZnType[] { vector3, component });
        }

        [Fact]
        public void Decode_ResolvesRenamedField_ThroughAlias()
        {
            using SerializationDiagnostics.Capture capture = SerializationDiagnostics.BeginCapture();
            TypeRegistry oldSchema = BuildOldSchema();
            var values = new StructValue();
            values.Fields["_speed"] = new ScalarValue(4.5);
            byte[] payload = StructValueTaggedCodec.Encode(oldSchema.FindClass("MoverComponent")!, values, oldSchema);

            TypeRegistry newSchema = BuildNewSchema();
            var restored = new StructValue();
            StructValueTaggedCodec.Decode(payload, newSchema.FindClass("MoverComponent")!, restored, newSchema);

            // 旧名 _speed の保存データが現行名 _velocity に入る(置き場は常に現行名)。
            Assert.Equal(4.5, ((ScalarValue)restored.Field("_velocity")!).AsDouble(), 5);
            Assert.Null(restored.Field("_speed"));
            Assert.Empty(WarningsFor(capture, "MoverComponent"));
        }

        [Fact]
        public void Decode_ResolvesNestedStructField_ThroughAlias()
        {
            using SerializationDiagnostics.Capture capture = SerializationDiagnostics.BeginCapture();
            TypeRegistry oldSchema = BuildOldSchema();
            var origin = new StructValue();
            origin.Fields["_x"] = new ScalarValue(1.25);
            origin.Fields["_y"] = new ScalarValue(2.5);
            var values = new StructValue();
            values.Fields["_origin"] = origin;
            byte[] payload = StructValueTaggedCodec.Encode(oldSchema.FindClass("MoverComponent")!, values, oldSchema);

            TypeRegistry newSchema = BuildNewSchema();
            var restored = new StructValue();
            StructValueTaggedCodec.Decode(payload, newSchema.FindClass("MoverComponent")!, restored, newSchema);

            var back = Assert.IsType<StructValue>(restored.Field("_origin"));
            Assert.Equal(1.25, ((ScalarValue)back.Field("_px")!).AsDouble(), 5);
            Assert.Equal(2.5, ((ScalarValue)back.Field("_y")!).AsDouble(), 5);
            Assert.Empty(WarningsFor(capture, "MoverComponent"));
            Assert.Empty(WarningsFor(capture, "Vector3f"));
        }

        [Fact]
        public void Decode_UnknownField_WarnsInsteadOfSilentDrop()
        {
            using SerializationDiagnostics.Capture capture = SerializationDiagnostics.BeginCapture();
            TypeRegistry oldSchema = BuildOldSchema();
            var values = new StructValue();
            values.Fields["_speed"] = new ScalarValue(4.5);
            byte[] payload = StructValueTaggedCodec.Encode(oldSchema.FindClass("MoverComponent")!, values, oldSchema);

            // alias なしの新スキーマ = 旧名は未知フィールド。
            var component = new ZnClass
            {
                Id = "MoverComponent",
                Name = "MoverComponent",
                Fields = new[] { new Property { Name = "_velocity", Type = ZnTypeRef.Float } },
            };
            var schema = new TypeRegistry("new", new ZnType[] { component });
            var restored = new StructValue();
            StructValueTaggedCodec.Decode(payload, component, restored, schema);

            Assert.Null(restored.Field("_velocity"));
            string warning = Assert.Single(WarningsFor(capture, "MoverComponent._speed"));
            Assert.Contains("破棄", warning);
        }

        [Fact]
        public void Decode_TypeMismatch_WarnsAndKeepsDefault()
        {
            using SerializationDiagnostics.Capture capture = SerializationDiagnostics.BeginCapture();
            TypeRegistry oldSchema = BuildOldSchema();
            var values = new StructValue();
            values.Fields["_speed"] = new ScalarValue(4.5);
            byte[] payload = StructValueTaggedCodec.Encode(oldSchema.FindClass("MoverComponent")!, values, oldSchema);

            // 同名 _speed のまま float → Vector3f へ型変更(wire Fixed32 vs スキーマ Struct)。
            var vector3 = new ZnStruct
            {
                Id = "Vector3f",
                Name = "Vector3f",
                Fields = new[] { new Property { Name = "_x", Type = ZnTypeRef.Float } },
            };
            var component = new ZnClass
            {
                Id = "MoverComponent",
                Name = "MoverComponent",
                Fields = new[] { new Property { Name = "_speed", Type = ZnTypeRef.Struct("Vector3f") } },
            };
            var schema = new TypeRegistry("new", new ZnType[] { vector3, component });
            var restored = new StructValue();
            StructValueTaggedCodec.Decode(payload, component, restored, schema);

            Assert.Null(restored.Field("_speed")); // 既定値のまま(壊さない)
            string warning = Assert.Single(WarningsFor(capture, "MoverComponent._speed"));
            Assert.Contains("型変更", warning);
        }

        [Fact]
        public void FieldPathApply_ResolvesRenamedRootField_ThroughAlias()
        {
            TypeRegistry schema = BuildNewSchema();
            ZnClass cls = schema.FindClass("MoverComponent")!;
            var target = new StructValue();

            // 旧名パスの上書き(リネーム前に保存された prefab 差分)。
            Assert.True(FieldPath.TryApply(schema, cls, target, "_speed", "4.5"));
            Assert.Equal(4.5, ((ScalarValue)target.Field("_velocity")!).AsDouble(), 5);
            Assert.Null(target.Field("_speed"));
        }

        [Fact]
        public void FieldPathApply_ResolvesRenamedNestedField_ThroughAlias()
        {
            TypeRegistry schema = BuildNewSchema();
            ZnClass cls = schema.FindClass("MoverComponent")!;
            var target = new StructValue();

            Assert.True(FieldPath.TryApply(schema, cls, target, "_origin._x", "1.25"));
            var origin = Assert.IsType<StructValue>(target.Field("_origin"));
            Assert.Equal(1.25, ((ScalarValue)origin.Field("_px")!).AsDouble(), 5);
            Assert.Null(origin.Field("_x"));
        }

        [Fact]
        public void SchemaLoader_ReadsAliases()
        {
            const string json = """
            {
                "schemaVersion": 1,
                "types": [
                    {
                        "name": "MoverComponent",
                        "category": "record",
                        "super": "Component",
                        "fields": [
                            { "name": "_velocity", "kind": "Float", "aliases": ["_speed", "_rate"] }
                        ]
                    },
                    { "name": "Component", "category": "record", "fields": [] }
                ]
            }
            """;
            TypeRegistry registry = ReflectionSchemaLoader.LoadFromJson(json);
            ZnClass cls = registry.FindClass("MoverComponent")!;
            Property field = Assert.Single(cls.Fields);
            Assert.Equal(new[] { "_speed", "_rate" }, field.Aliases);
            Assert.True(field.MatchesName("_velocity"));
            Assert.True(field.MatchesName("_speed"));
            Assert.True(field.MatchesName("_rate"));
            Assert.False(field.MatchesName("_other"));
        }
    }
}
