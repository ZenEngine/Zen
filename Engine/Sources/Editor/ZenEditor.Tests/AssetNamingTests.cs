using Xunit;
using ZenEditor.Core.Assets;

namespace ZenEditor.Tests
{
    /// <summary>
    /// <see cref="AssetNaming"/> の正規化ルール。アセット名は空白・<c>^</c>・<c>/</c>・<c>?</c> 等を含めない。
    /// </summary>
    public sealed class AssetNamingTests
    {
        [Theory]
        [InlineData("New Level", "NewLevel")]           // 空白除去("New Level" → "NewLevel")
        [InlineData("a^b/c?d e", "abcde")]              // ^ / ? 空白を除去
        [InlineData("Sponza Copy", "SponzaCopy")]       // 複製名の空白も除去
        [InlineData("Clean", "Clean")]                  // 問題なければそのまま
        public void Sanitize_RemovesForbiddenChars(string input, string expected)
        {
            Assert.Equal(expected, AssetNaming.Sanitize(input));
        }

        [Fact]
        public void Sanitize_EmptyResult_UsesFallback()
        {
            Assert.Equal("Asset", AssetNaming.Sanitize("^ /?"));
            Assert.Equal("Asset", AssetNaming.Sanitize(""));
        }

        [Fact]
        public void SanitizeFileName_PreservesExtension()
        {
            Assert.Equal("NewLevel.znasset", AssetNaming.SanitizeFileName("New Level.znasset"));
            Assert.Equal("SponzaCopy.znasset", AssetNaming.SanitizeFileName("Sponza Copy.znasset"));
        }

        [Theory]
        [InlineData("NewLevel", true)]
        [InlineData("New Level", false)]                // 空白
        [InlineData("a^b", false)]                      // ^
        [InlineData("a/b", false)]                      // /
        [InlineData("a?b", false)]                      // ?
        [InlineData("", false)]                         // 空
        public void IsValid_RejectsForbidden(string name, bool expected)
        {
            Assert.Equal(expected, AssetNaming.IsValid(name));
        }
    }
}
