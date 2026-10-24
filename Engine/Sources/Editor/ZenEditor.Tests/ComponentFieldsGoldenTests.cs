using Xunit;
using ZenEditor.Core.Serialization;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Schema;

namespace ZenEditor.Tests
{
    /// <summary>
    /// ランタイム → エディタの書き戻し document(C++ WriteNamedFieldDocument。コンポーネント編集 visualizer の結果)の
    /// 言語境界の golden。同一バイト列を C++ 側(EngineTests/EntityAssemblyTest.cpp の WrittenDocumentMatchesCSharpGolden)が
    /// 書き出して照合する。C# の codec が同じ値を書くと同じバイト列になり、読むと同じ値になること = どの型の編集も
    /// 汎用の受け手(ComponentFieldsSyncContribution)で戻せることの根拠。割れたら両言語を同時に直すこと。
    /// </summary>
    public sealed class ComponentFieldsGoldenTests
    {
        // C++ 側と同一の定数(SplineComponent: 既定の 2 点・点 1 を Linear(接線は計算値 (4,0,0) を書き写し)・閉じる)。
        private const string GoldenHex =
            "5A54465302000B5F636C6F7365644C6F6F70010101075F706F696E7473088D02020783010D61727269766554616E67656E74071B025F78040400000000025F79040400000000025F7A0404000000000C6C6561766554616E67656E74071B025F78040400000000025F79040400000000025F7A04040000000008706F736974696F6E071B025F78040400000000025F79040400000000025F7A04040000000004747970650201000783010D61727269766554616E67656E74071B025F78040400008040025F79040400000000025F7A0404000000000C6C6561766554616E67656E74071B025F78040400008040025F79040400000000025F7A04040000000008706F736974696F6E071B025F78040400008040025F79040400000000025F7A0404000000000474797065020106";

        private const string Json = """
        { "schemaVersion":1, "types":[
          { "name":"EntityComponent", "id":1, "category":"record", "fields":[] },
          { "name":"Vector3f", "id":2, "category":"record", "fields":[
              { "name":"_x", "kind":"Float" }, { "name":"_y", "kind":"Float" }, { "name":"_z", "kind":"Float" } ] },
          { "name":"SplinePointType", "id":3, "category":"enum", "underlying":"UInt8", "values":[
              { "name":"Auto", "value":0 }, { "name":"Curve", "value":1 }, { "name":"CurveBreak", "value":2 },
              { "name":"Linear", "value":3 }, { "name":"Constant", "value":4 } ] },
          { "name":"SplinePoint", "id":4, "category":"record", "fields":[
              { "name":"position", "kind":"Struct", "type":"Vector3f" },
              { "name":"arriveTangent", "kind":"Struct", "type":"Vector3f" },
              { "name":"leaveTangent", "kind":"Struct", "type":"Vector3f" },
              { "name":"type", "kind":"Enum", "type":"SplinePointType" } ] },
          { "name":"SplineComponent", "id":5, "category":"record", "super":"EntityComponent", "fields":[
              { "name":"_points", "kind":"Vector", "element":{ "kind":"Struct", "type":"SplinePoint" } },
              { "name":"_closedLoop", "kind":"Bool" } ] }
        ] }
        """;

        private static StructValue Vector3(float x, float y, float z)
        {
            var value = new StructValue();
            value.Fields["_x"] = new ScalarValue(x);
            value.Fields["_y"] = new ScalarValue(y);
            value.Fields["_z"] = new ScalarValue(z);
            return value;
        }

        private static StructValue Point(float x, float tangentX, long type)
        {
            var point = new StructValue();
            point.Fields["position"] = Vector3(x, 0, 0);
            point.Fields["arriveTangent"] = Vector3(tangentX, 0, 0);
            point.Fields["leaveTangent"] = Vector3(tangentX, 0, 0);
            point.Fields["type"] = new EnumValue(type);
            return point;
        }

        [Fact]
        public void CSharpEncodingMatchesTheCppDocument()
        {
            TypeRegistry registry = ReflectionSchemaLoader.LoadFromJson(Json);
            ZnClass spline = registry.FindClass("SplineComponent")!;
            var values = new StructValue();
            var points = new ArrayValue();
            points.Items.Add(Point(0, 0, 0));
            points.Items.Add(Point(4, 4, 3));
            values.Fields["_points"] = points;
            values.Fields["_closedLoop"] = new ScalarValue(true);

            Assert.Equal(GoldenHex, System.Convert.ToHexString(StructValueTaggedCodec.Encode(spline, values, registry)));
        }

        [Fact]
        public void CppDocumentDecodesIntoTheValueModel()
        {
            TypeRegistry registry = ReflectionSchemaLoader.LoadFromJson(Json);
            ZnClass spline = registry.FindClass("SplineComponent")!;
            var values = new StructValue();
            StructValueTaggedCodec.Decode(System.Convert.FromHexString(GoldenHex), spline, values, registry);

            Assert.True(((ScalarValue)values.Field("_closedLoop")!).AsBool());
            var points = Assert.IsType<ArrayValue>(values.Field("_points"));
            Assert.Equal(2, points.Items.Count);
            var second = Assert.IsType<StructValue>(points.Items[1]);
            Assert.Equal(3L, Assert.IsType<EnumValue>(second.Field("type")).Underlying);
            Assert.Equal(4.0, ((ScalarValue)((StructValue)second.Field("leaveTangent")!).Field("_x")!).AsDouble());
        }
    }
}
