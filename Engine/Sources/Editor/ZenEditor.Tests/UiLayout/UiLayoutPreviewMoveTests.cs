using Xunit;
using ZenEditor.UiLayoutEditor.Integration;

namespace ZenEditor.Tests.UiLayout
{
    /// <summary>プレビューの Moved("パス|x|y")の読み取り。ルートのパスは空文字。</summary>
    public sealed class UiLayoutPreviewMoveTests
    {
        [Theory]
        [InlineData("0/2|120|-40", "0/2", 120f, -40f)]
        [InlineData("|0|0", "", 0f, 0f)]
        public void TryParseMove_ReadsPathAndOffset(string text, string path, float x, float y)
        {
            Assert.True(UiLayoutPreviewSession.TryParseMove(text, out string p, out float px, out float py));
            Assert.Equal((path, x, y), (p, px, py));
        }

        [Theory]
        [InlineData("0/2|120")]
        [InlineData("0/2|a|1")]
        [InlineData("")]
        public void TryParseMove_RejectsMalformed(string text) =>
            Assert.False(UiLayoutPreviewSession.TryParseMove(text, out _, out _, out _));
    }
}
