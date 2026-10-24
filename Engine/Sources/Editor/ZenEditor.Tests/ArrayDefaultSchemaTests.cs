using Xunit;
using ZenEditor.Core.Serialization;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Schema;

namespace ZenEditor.Tests
{
    /// <summary>
    /// schema.json の配列(Vector)フィールドの "default"(C++ の初期化子。例 SplineComponent._points の 2 点)が
    /// エディタの新規作成値になること、struct 既定のサブフィールドが **schema の型で**読まれること
    /// (enum = <see cref="EnumValue"/>・float = float)を検証する。以前は配列の既定が出ず新規の Spline が点 0 個になり、
    /// struct 既定の enum は JSON の数値(double)のままだった。
    /// </summary>
    public sealed class ArrayDefaultSchemaTests
    {
        private const string Json = """
        { "schemaVersion":1, "types":[
          { "name":"EntityComponent", "id":1, "category":"record", "fields":[] },
          { "name":"Vector3f", "id":2, "category":"record", "fields":[
              { "name":"_x", "kind":"Float" }, { "name":"_y", "kind":"Float" }, { "name":"_z", "kind":"Float" } ] },
          { "name":"SplinePointType", "id":3, "category":"enum", "underlying":"UInt8", "values":[
              { "name":"Auto", "value":0 }, { "name":"Curve", "value":1 } ] },
          { "name":"SplinePoint", "id":4, "category":"record", "fields":[
              { "name":"position", "kind":"Struct", "type":"Vector3f" },
              { "name":"type", "kind":"Enum", "type":"SplinePointType" } ] },
          { "name":"SplineComponent", "id":5, "category":"record", "super":"EntityComponent", "fields":[
              { "name":"_points", "kind":"Vector", "element":{ "kind":"Struct", "type":"SplinePoint" },
                "default":[
                  { "position":{ "_x":0.0, "_y":0.0, "_z":0.0 }, "type":0 },
                  { "position":{ "_x":4.0, "_y":0.0, "_z":0.0 }, "type":1 } ] },
              { "name":"_weights", "kind":"Vector", "element":{ "kind":"Float" }, "default":[ 0.5, 2.0 ] },
              { "name":"_closedLoop", "kind":"Bool", "default":false } ] }
        ] }
        """;

        [Fact]
        public void ArrayDefault_BecomesTheNewComponentValue()
        {
            TypeRegistry registry = ReflectionSchemaLoader.LoadFromJson(Json);
            StructValue values = DefaultValues.ForClass(registry, registry.FindClass("SplineComponent")!);

            var points = Assert.IsType<ArrayValue>(values.Field("_points"));
            Assert.Equal(2, points.Items.Count);
            var second = Assert.IsType<StructValue>(points.Items[1]);
            var position = Assert.IsType<StructValue>(second.Field("position"));
            Assert.Equal(4.0f, Assert.IsType<float>(((ScalarValue)position.Field("_x")!).Boxed));
            // struct 既定の enum サブフィールドは EnumValue(JSON の数値のままにしない)。
            Assert.Equal(1L, Assert.IsType<EnumValue>(second.Field("type")).Underlying);

            var weights = Assert.IsType<ArrayValue>(values.Field("_weights"));
            Assert.Equal(new object?[] { 0.5f, 2.0f }, weights.Items.ConvertAll(v => ((ScalarValue)v).Boxed));
        }

        [Fact]
        public void ArrayDefault_EncodesLikeAnyOtherValue()
        {
            // 新規作成値がそのままランタイムへ送れる(ZTFS の往復で点列が崩れない)。
            TypeRegistry registry = ReflectionSchemaLoader.LoadFromJson(Json);
            ZnClass spline = registry.FindClass("SplineComponent")!;
            StructValue values = DefaultValues.ForClass(registry, spline);
            byte[] encoded = StructValueTaggedCodec.Encode(spline, values, registry);

            var decoded = DefaultValues.ForClass(registry, spline);
            ((ArrayValue)decoded.Field("_points")!).Items.Clear();
            StructValueTaggedCodec.Decode(encoded, spline, decoded, registry);

            var points = Assert.IsType<ArrayValue>(decoded.Field("_points"));
            Assert.Equal(2, points.Items.Count);
            Assert.Equal(1L, Assert.IsType<EnumValue>(((StructValue)points.Items[1]).Field("type")).Underlying);
        }
    }
}
