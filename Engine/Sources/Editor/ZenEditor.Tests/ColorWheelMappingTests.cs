using Xunit;
using ZenEditor.Controls;

namespace ZenEditor.Tests
{
    /// <summary>カラーグレーディングのホイールの値 ⇄ 円の中の点の対応(Docs/Design/ColorGrading.md §6)。</summary>
    public sealed class ColorWheelMappingTests
    {
        [Fact]
        public void NeutralIsTheCenter()
        {
            Assert.Equal((0.0, 0.0), ColorWheelMapping.ToWheel(0, 0, 0, neutral: 0, range: 0.25));
            Assert.Equal((0.0, 0.0), ColorWheelMapping.ToWheel(1, 1, 1, neutral: 1, range: 0.5));
            // 3 成分が同じだけずれていても色の偏りは無い(全体の明るさは点ではなく master と平均の担当)。
            Assert.Equal(0.0, ColorWheelMapping.ToWheel(0.1, 0.1, 0.1, neutral: 0, range: 0.25).Radius);
        }

        [Theory]
        [InlineData(0.0, 0.5)]
        [InlineData(60.0, 1.0)]
        [InlineData(200.0, 0.3)]
        [InlineData(330.0, 0.8)]
        public void PuckRoundTripsAndKeepsTheMean(double hue, double radius)
        {
            (double r, double g, double b) = ColorWheelMapping.FromWheel(hue, radius, 0.05, 0.02, 0.08, neutral: 0, range: 0.25);
            Assert.Equal((0.05 + 0.02 + 0.08) / 3, (r + g + b) / 3, 9);
            (double h, double rad) = ColorWheelMapping.ToWheel(r, g, b, neutral: 0, range: 0.25);
            Assert.Equal(hue, h, 6);
            Assert.Equal(radius, rad, 6);
        }

        [Fact]
        public void RedDirectionRaisesRedForGain()
        {
            (double r, double g, double b) = ColorWheelMapping.FromWheel(0, 1, 1, 1, 1, neutral: 1, range: 0.5);
            Assert.True(r > 1 && g < 1 && b < 1);
            Assert.Equal(0.5, r - g, 9); // 半径 1 = 偏りの幅が range
            Assert.Equal(g, b, 9);
        }
    }
}
