using Xunit;
using ZenEditor.ReferenceViewer;

namespace ZenEditor.Tests
{
    /// <summary>リファレンスビューアの遷移履歴(戻る/進む)の純ロジックテスト。</summary>
    public class ReferenceViewerHistoryTests
    {
        private static readonly AssetId A = new(1, 0);
        private static readonly AssetId B = new(2, 0);
        private static readonly AssetId C = new(3, 0);

        [Fact]
        public void Initial_HasNoBackOrForward()
        {
            var h = new ReferenceNavigationHistory();
            h.Reset(A);
            Assert.Equal(A, h.Current);
            Assert.False(h.CanBack);
            Assert.False(h.CanForward);
        }

        [Fact]
        public void NavigateTo_PushesCurrent_AndEnablesBack()
        {
            var h = new ReferenceNavigationHistory();
            h.Reset(A);
            Assert.True(h.NavigateTo(B));
            Assert.Equal(B, h.Current);
            Assert.True(h.CanBack);
            Assert.False(h.CanForward);
        }

        [Fact]
        public void NavigateTo_SameId_IsNoOp()
        {
            var h = new ReferenceNavigationHistory();
            h.Reset(A);
            Assert.False(h.NavigateTo(A)); // 同一 id への再遷移は履歴を汚さない
            Assert.Equal(A, h.Current);
            Assert.False(h.CanBack);
        }

        [Fact]
        public void Back_ReturnsToPrevious_AndEnablesForward()
        {
            var h = new ReferenceNavigationHistory();
            h.Reset(A);
            h.NavigateTo(B);
            h.NavigateTo(C);

            Assert.True(h.Back());
            Assert.Equal(B, h.Current);
            Assert.True(h.CanForward);

            Assert.True(h.Back());
            Assert.Equal(A, h.Current);
            Assert.False(h.CanBack);
        }

        [Fact]
        public void Forward_RedoesNavigation()
        {
            var h = new ReferenceNavigationHistory();
            h.Reset(A);
            h.NavigateTo(B);
            h.Back();

            Assert.True(h.Forward());
            Assert.Equal(B, h.Current);
            Assert.False(h.CanForward);
            Assert.True(h.CanBack);
        }

        [Fact]
        public void NavigateTo_ClearsForwardStack()
        {
            var h = new ReferenceNavigationHistory();
            h.Reset(A);
            h.NavigateTo(B);
            h.Back();          // A に戻る。進む側に B
            h.NavigateTo(C);   // 分岐 → 進む側は破棄

            Assert.False(h.CanForward);
            Assert.Equal(C, h.Current);
            Assert.True(h.Back());
            Assert.Equal(A, h.Current);
        }

        [Fact]
        public void BackForward_WhenEmpty_ReturnFalse()
        {
            var h = new ReferenceNavigationHistory();
            h.Reset(A);
            Assert.False(h.Back());
            Assert.False(h.Forward());
            Assert.Equal(A, h.Current);
        }

        [Fact]
        public void Reset_ClearsHistory()
        {
            var h = new ReferenceNavigationHistory();
            h.Reset(A);
            h.NavigateTo(B);
            h.Back();

            h.Reset(C); // 外部からの Open は起点を差し替え、履歴を捨てる
            Assert.Equal(C, h.Current);
            Assert.False(h.CanBack);
            Assert.False(h.CanForward);
        }
    }
}
