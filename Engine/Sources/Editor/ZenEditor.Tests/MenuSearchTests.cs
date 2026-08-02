using System;
using System.Collections.Generic;
using System.Linq;
using System.Windows.Input;
using Xunit;
using ZenEditor.Extensibility;

namespace ZenEditor.Tests
{
    /// <summary>メニュー内検索の純ロジック(flatten / 部分一致 / 閾値判定)のテスト。</summary>
    public class MenuSearchTests
    {
        private sealed class NopCommand : ICommand
        {
            public event EventHandler? CanExecuteChanged { add { } remove { } }
            public bool CanExecute(object? parameter) => true;
            public void Execute(object? parameter) { }
        }

        private static MenuNode Leaf(string label) => new() { Label = label, Command = new NopCommand() };

        private static MenuNode Sub(string label, params MenuNode[] children) =>
            new() { Label = label, Children = children };

        // ---- CountItems(閾値判定の元)----

        [Fact]
        public void CountItems_CountsLeavesRecursively_IgnoringSeparatorsAndSubmenuHeaders()
        {
            var nodes = new[]
            {
                Leaf("A"),
                MenuNode.Separator,
                Sub("Sub", Leaf("B"), Sub("Nested", Leaf("C"), Leaf("D"))),
            };

            // 葉は A, B, C, D の 4。セパレータとサブメニュー見出しは数えない。
            Assert.Equal(4, MenuSearch.CountItems(nodes));
        }

        [Fact]
        public void ShouldOfferSearch_AtThreshold_False_OverThreshold_True()
        {
            List<MenuNode> exact = Enumerable.Range(0, MenuSearch.DefaultThreshold)
                .Select(i => Leaf($"Item {i}")).Cast<MenuNode>().ToList();
            Assert.False(MenuSearch.ShouldOfferSearch(exact)); // ちょうど閾値 = 出さない

            exact.Add(Leaf("One More"));
            Assert.True(MenuSearch.ShouldOfferSearch(exact)); // 超過 = 出す
        }

        [Fact]
        public void ShouldOfferSearch_CountsNestedItems()
        {
            // 直下は 1 項目でも、サブメニュー内を含めた総数で判定する。
            var nodes = new[]
            {
                Sub("Big", Enumerable.Range(0, 21).Select(i => Leaf($"N{i}")).Cast<MenuNode>().ToArray()),
            };
            Assert.True(MenuSearch.ShouldOfferSearch(nodes));
        }

        // ---- Filter(flatten + 部分一致)----

        [Fact]
        public void Filter_EmptyOrWhitespaceQuery_ReturnsEmpty()
        {
            var nodes = new[] { Leaf("Undo") };
            Assert.Empty(MenuSearch.Filter(nodes, null));
            Assert.Empty(MenuSearch.Filter(nodes, ""));
            Assert.Empty(MenuSearch.Filter(nodes, "   "));
        }

        [Fact]
        public void Filter_MatchesPartial_CaseInsensitive()
        {
            var nodes = new[] { Leaf("Undo"), Leaf("Redo"), Leaf("Underline") };

            IReadOnlyList<MenuSearchMatch> matches = MenuSearch.Filter(nodes, "und");

            Assert.Equal(new[] { "Undo", "Underline" }, matches.Select(m => m.Node.Label));
        }

        [Fact]
        public void Filter_FlattensAllLevels_AndBuildsParentPath()
        {
            var nodes = new[]
            {
                Leaf("Save"),
                Sub("Edit",
                    Leaf("Undo"),
                    Sub("History", Leaf("Undo History"))),
            };

            IReadOnlyList<MenuSearchMatch> matches = MenuSearch.Filter(nodes, "undo");

            Assert.Equal(2, matches.Count);
            Assert.Equal("Undo", matches[0].Node.Label);
            Assert.Equal("Edit", matches[0].Path);
            Assert.Equal("Undo History", matches[1].Node.Label);
            Assert.Equal("Edit > History", matches[1].Path);
        }

        [Fact]
        public void Filter_RootLevelMatch_HasEmptyPath()
        {
            var matches = MenuSearch.Filter(new[] { Leaf("Save") }, "sav");
            Assert.Single(matches);
            Assert.Equal(string.Empty, matches[0].Path);
        }

        [Fact]
        public void Filter_SkipsSeparators_AndNonExecutableLeaves()
        {
            var nodes = new[]
            {
                MenuNode.Separator,
                new MenuNode { Label = "Undo (label only)" }, // Command 無し = 実行できない葉
                Leaf("Undo"),
            };

            var matches = MenuSearch.Filter(nodes, "undo");

            Assert.Single(matches);
            Assert.Equal("Undo", matches[0].Node.Label);
        }

        [Fact]
        public void Filter_TrimsQuery()
        {
            var matches = MenuSearch.Filter(new[] { Leaf("Undo") }, "  undo  ");
            Assert.Single(matches);
        }
    }
}
