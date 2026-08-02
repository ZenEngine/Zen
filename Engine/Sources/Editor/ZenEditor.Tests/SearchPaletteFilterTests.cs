using System.Collections.Generic;
using System.Linq;
using Xunit;
using ZenEditor.UI;

namespace ZenEditor.Tests
{
    /// <summary>SearchPalette のフィルタ純関数のテスト(ウィジェット本体は UITests 側)。</summary>
    public class SearchPaletteFilterTests
    {
        private static SearchPaletteItem Item(string name) =>
            new() { DisplayName = name, Execute = () => { } };

        [Fact]
        public void Filter_EmptyQuery_ReturnsAll()
        {
            var items = new[] { Item("Add"), Item("Multiply") };
            Assert.Same(items, SearchPaletteFilter.Filter(items, null));
            Assert.Same(items, SearchPaletteFilter.Filter(items, "  "));
        }

        [Fact]
        public void Filter_PartialMatch_CaseInsensitive()
        {
            var items = new[] { Item("Texture Sample"), Item("Texture Coordinate"), Item("Add") };

            IReadOnlyList<SearchPaletteItem> filtered = SearchPaletteFilter.Filter(items, "TEXT");

            Assert.Equal(
                new[] { "Texture Sample", "Texture Coordinate" },
                filtered.Select(i => i.DisplayName));
        }

        [Fact]
        public void Filter_NoMatch_ReturnsEmpty()
        {
            var items = new[] { Item("Add") };
            Assert.Empty(SearchPaletteFilter.Filter(items, "zzz"));
        }
    }
}
