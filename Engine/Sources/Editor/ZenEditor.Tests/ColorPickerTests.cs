using Xunit;
using ZenEditor.Controls;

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
            // RRGGBBAA: '#' 無し・アルファ省略なし(UE の Hex 欄と同じ)。
            Assert.Equal("FF8000FF", ColorMath.ToHex(255, 128, 0, 255));
            Assert.True(ColorMath.TryParseHex("#FF8000", out byte r, out byte g, out byte b, out byte a));
            Assert.Equal(255, r);
            Assert.Equal(128, g);
            Assert.Equal(0, b);
            Assert.Equal(255, a);
        }

        // コントロールの連動(R/HSV/Hex/Color の相互更新)は UITests/ColorPickerTests(ヘッドレス
        // Avalonia)側。ここは純関数(ColorMath)のみ。
    }
}
