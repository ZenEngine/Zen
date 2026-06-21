using Xunit;
using ZenEditor.UI.Controls;

namespace ZenEditor.Tests
{
    public class ColorPickerTests
    {
        [Theory]
        [InlineData(1.0, 0.0, 0.0)]
        [InlineData(0.0, 1.0, 0.0)]
        [InlineData(0.0, 0.0, 1.0)]
        [InlineData(0.2, 0.5, 0.8)]
        [InlineData(0.7, 0.7, 0.7)]
        public void RgbHsv_Roundtrip(double r, double g, double b)
        {
            (double h, double s, double v) = ColorMath.RgbToHsv(r, g, b);
            (double r2, double g2, double b2) = ColorMath.HsvToRgb(h, s, v);
            Assert.Equal(r, r2, 3);
            Assert.Equal(g, g2, 3);
            Assert.Equal(b, b2, 3);
        }

        [Theory]
        [InlineData(0.0)]
        [InlineData(0.18)]
        [InlineData(0.5)]
        [InlineData(1.0)]
        public void Gamma_Roundtrip(float c)
        {
            Assert.Equal(c, ColorMath.SrgbToLinear(ColorMath.LinearToSrgb(c)), 4);
        }

        [Fact]
        public void Hex_FormatAndParse()
        {
            Assert.Equal("#FF8000", ColorMath.ToHex(255, 128, 0, 255));
            Assert.True(ColorMath.TryParseHex("#FF8000", out byte r, out byte g, out byte b, out byte a));
            Assert.Equal(255, r);
            Assert.Equal(128, g);
            Assert.Equal(0, b);
            Assert.Equal(255, a);
        }

        [Fact]
        public void Vm_EditLinearR_UpdatesHexAndColor()
        {
            var vm = new ColorPickerViewModel(); // 既定は白(線形 1,1,1,1)
            vm.R = 0f;

            Assert.Equal(0f, vm.Color.R);
            Assert.Equal("#00FFFF", vm.Hex); // sRGB(0,1,1)
        }

        [Fact]
        public void Vm_SetHex_UpdatesLinearRgba()
        {
            var vm = new ColorPickerViewModel();
            vm.Hex = "#000000";

            Assert.Equal(0f, vm.Color.R, 4);
            Assert.Equal(0f, vm.Color.G, 4);
            Assert.Equal(0f, vm.Color.B, 4);
        }

        [Fact]
        public void Vm_EditHsvHue_KeepsHue_NoJumpAtZeroSat()
        {
            var vm = new ColorPickerViewModel();
            vm.Sat = 0.0; // 彩度0
            vm.Hue = 200; // 色相を設定

            // 彩度0でも色相は保持される(飛ばない)。
            Assert.Equal(200, vm.Hue, 1);
        }
    }
}
