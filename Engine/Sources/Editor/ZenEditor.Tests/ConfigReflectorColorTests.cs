using System.ComponentModel;
using Xunit;
using ZenEditor.Mathematics;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Config;

namespace ZenEditor.Tests
{
    /// <summary>
    /// LinearColor は R/G/B/A が(属性無しの)public フィールド。ConfigReflector がそれを
    /// 展開してスキーマ化・読み書きできることを検証する(DetailPanel の ColorPicker 連携の前提)。
    /// </summary>
    public class ConfigReflectorColorTests
    {
        private sealed class Holder
        {
            [DisplayName("Tint")]
            public LinearColor Tint { get; set; } = new(0.1f, 0.2f, 0.3f, 1.0f);
        }

        [Fact]
        public void LinearColor_Schema_HasRgbaFields()
        {
            ConfigSchema schema = ConfigReflector.BuildSchema(typeof(Holder));
            ZnStruct? lc = schema.Registry.FindStruct("ZenEditor.Mathematics.LinearColor");
            Assert.NotNull(lc);
            Assert.Contains(lc!.Fields, f => f.Name == "R");
            Assert.Contains(lc.Fields, f => f.Name == "A");
        }

        [Fact]
        public void LinearColor_Read_PopulatesFields()
        {
            StructValue sv = ConfigReflector.ReadValues(new Holder());
            var tint = sv.Field("Tint") as StructValue;
            Assert.NotNull(tint);
            Assert.Equal(0.2, ((ScalarValue)tint!.Field("G")!).AsDouble(), 4);
        }

        [Fact]
        public void LinearColor_Write_AppliesBack()
        {
            var holder = new Holder();
            var tint = new StructValue();
            tint.Fields["R"] = new ScalarValue(0.5);
            tint.Fields["G"] = new ScalarValue(0.6);
            tint.Fields["B"] = new ScalarValue(0.7);
            tint.Fields["A"] = new ScalarValue(0.8);
            var edited = new StructValue();
            edited.Fields["Tint"] = tint;

            ConfigReflector.WriteValues(holder, edited);

            Assert.Equal(0.5f, holder.Tint.R, 4);
            Assert.Equal(0.8f, holder.Tint.A, 4);
        }
    }
}
