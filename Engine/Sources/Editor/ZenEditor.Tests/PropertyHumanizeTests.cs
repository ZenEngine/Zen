using Xunit;
using ZenEditor.Reflection;

namespace ZenEditor.Tests
{
    /// <summary>
    /// reflection 実フィールド名 → 表示名の整形(<see cref="Property.Humanize"/>)。
    /// 生の Name は変えず表示時にだけ使う。先頭 '_' 除去 + 先頭大文字化(UpperCamel)のみ。
    /// </summary>
    public class PropertyHumanizeTests
    {
        [Theory]
        [InlineData("_location", "Location")]   // 先頭 '_' 除去 + 先頭大文字化
        [InlineData("_x", "X")]
        [InlineData("_fieldOfView", "FieldOfView")] // スペース分割はしない(UpperCamel のまま)
        [InlineData("RelativeLocation", "RelativeLocation")] // 既に UpperCamel は変化なし
        [InlineData("_bVisible", "BVisible")]   // bool の "b" は消さない
        [InlineData("_relative_location", "Relative_location")] // 途中の '_' は触らない
        [InlineData("", "")]
        [InlineData("_", "_")] // 装飾のみは元を返す
        public void Humanize(string input, string expected)
        {
            Assert.Equal(expected, Property.Humanize(input));
        }

        [Fact]
        public void EffectiveDisplayName_PrefersExplicitDisplayName()
        {
            var p = new Property { Name = "_location", DisplayName = "World Pos", Type = ZnTypeRef.Struct("Vector3") };
            Assert.Equal("World Pos", p.EffectiveDisplayName);
        }

        [Fact]
        public void EffectiveDisplayName_FallsBackToHumanizedName()
        {
            var p = new Property { Name = "_location", Type = ZnTypeRef.Struct("Vector3") };
            Assert.Equal("Location", p.EffectiveDisplayName);
        }
    }
}
