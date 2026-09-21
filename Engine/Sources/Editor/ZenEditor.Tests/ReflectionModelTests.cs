using System.Linq;
using Xunit;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Mock;

namespace ZenEditor.Tests
{
    public class ReflectionModelTests
    {
        private static TypeRegistry Schema() => MockSchemaProvider.Build();

        [Fact]
        public void GetAllFields_IncludesInheritedFirst()
        {
            TypeRegistry reg = Schema();
            ZnClass cls = reg.FindClass("StaticMeshComponent")!;

            var names = reg.GetAllFields(cls).Select(f => f.Name).ToArray();

            // 継承元(SceneComponent)のフィールドが先、派生のフィールドが後。
            Assert.Equal(
                new[]
                {
                    "RelativeLocation", "Mobility",   // SceneComponent(可視性はエンティティ側へ移ったのでフィールドに無い)
                    "bCastShadow", "BoundsScale", "OverriddenLightMapRes", "OverlayColor", "ComponentTags", // StaticMeshComponent
                },
                names);
        }

        [Fact]
        public void Resolve_StructRef_ReturnsStructDef()
        {
            TypeRegistry reg = Schema();
            ZnType? resolved = reg.Resolve(ZnTypeRef.Struct("Vector3"));

            ZnStruct st = Assert.IsType<ZnStruct>(resolved);
            Assert.Equal(new[] { "X", "Y", "Z" }, st.Fields.Select(f => f.Name));
        }

        [Fact]
        public void DefaultValues_BuildsNestedDefaults()
        {
            TypeRegistry reg = Schema();
            ZnClass cls = reg.FindClass("StaticMeshComponent")!;

            StructValue def = DefaultValues.ForClass(reg, cls);

            // enum は先頭項目(Static=0)。
            var mobility = Assert.IsType<EnumValue>(def.Fields["Mobility"]);
            Assert.Equal(0, mobility.Underlying);

            // struct は再帰展開され、X/Y/Z を持つ。
            var loc = Assert.IsType<StructValue>(def.Fields["RelativeLocation"]);
            Assert.Equal(new[] { "X", "Y", "Z" }, loc.Fields.Keys.OrderBy(k => k));

            // 配列は空で初期化。
            Assert.IsType<ArrayValue>(def.Fields["ComponentTags"]);
        }

        [Fact]
        public void Clone_IsDeep()
        {
            var original = new StructValue();
            original.Fields["V"] = new ScalarValue(1.0);

            var copy = (StructValue)original.Clone();
            ((ScalarValue)copy.Fields["V"]).Boxed = 2.0;

            Assert.Equal(1.0, ((ScalarValue)original.Fields["V"]).AsDouble());
            Assert.Equal(2.0, ((ScalarValue)copy.Fields["V"]).AsDouble());
        }

        [Fact]
        public void Meta_ClampParsed()
        {
            TypeRegistry reg = Schema();
            Property bounds = reg.GetAllFields(reg.FindClass("StaticMeshComponent")!)
                .First(p => p.Name == "BoundsScale");

            Assert.True(bounds.TryGetMetaFloat("ClampMin", out double min));
            Assert.Equal(0, min);
            Assert.True(bounds.TryGetMetaFloat("UIMax", out double max));
            Assert.Equal(10, max);
        }
    }
}
