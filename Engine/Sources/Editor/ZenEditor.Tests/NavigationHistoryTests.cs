using Xunit;
using ZenEditor.ContentsBrowser.ViewModels;

namespace ZenEditor.Tests
{
    public class NavigationHistoryTests
    {
        [Fact]
        public void Initial_HasNoBackOrForward()
        {
            var h = new NavigationHistory("/");
            Assert.Equal("/", h.Current);
            Assert.False(h.CanBack);
            Assert.False(h.CanForward);
        }

        [Fact]
        public void NavigateTo_UpdatesCurrent_AndEnablesBack()
        {
            var h = new NavigationHistory("/");
            h.NavigateTo("/Assets");
            Assert.Equal("/Assets", h.Current);
            Assert.True(h.CanBack);
            Assert.False(h.CanForward);
        }

        [Fact]
        public void NavigateTo_SamePath_IsNoOp()
        {
            var h = new NavigationHistory("/Assets");
            h.NavigateTo("/Assets");
            Assert.False(h.CanBack);
        }

        [Fact]
        public void Back_ReturnsToPrevious_AndEnablesForward()
        {
            var h = new NavigationHistory("/");
            h.NavigateTo("/Assets");
            h.NavigateTo("/Assets/Fonts");

            Assert.True(h.Back());
            Assert.Equal("/Assets", h.Current);
            Assert.True(h.CanForward);

            Assert.True(h.Back());
            Assert.Equal("/", h.Current);
            Assert.False(h.CanBack);
        }

        [Fact]
        public void Forward_RedoesNavigation()
        {
            var h = new NavigationHistory("/");
            h.NavigateTo("/Assets");
            h.Back();

            Assert.True(h.Forward());
            Assert.Equal("/Assets", h.Current);
            Assert.False(h.CanForward);
        }

        [Fact]
        public void NavigateTo_ClearsForwardStack()
        {
            var h = new NavigationHistory("/");
            h.NavigateTo("/Assets");
            h.Back();                 // back to "/", forward has "/Assets"
            h.NavigateTo("/Other");   // 分岐 → forward は破棄

            Assert.False(h.CanForward);
            Assert.Equal("/Other", h.Current);
        }

        [Fact]
        public void Back_WhenEmpty_ReturnsFalse()
        {
            var h = new NavigationHistory("/");
            Assert.False(h.Back());
            Assert.False(h.Forward());
        }
    }
}
