using System.Collections.Generic;
using ZenEditor.ContentBrowser.ViewModels;
using Xunit;

namespace ZenEditor.Tests
{
    public class NaturalStringComparerTests
    {
        [Fact]
        public void Sorts_Numbers_Naturally_Not_Lexically()
        {
            var items = new List<string> { "10", "2", "1", "20", "3" };
            items.Sort(NaturalStringComparer.Compare);
            Assert.Equal(new[] { "1", "2", "3", "10", "20" }, items);
        }

        [Fact]
        public void Sorts_Mixed_Text_And_Numbers()
        {
            var items = new List<string> { "Item10", "Item2", "Item1", "Item20" };
            items.Sort(NaturalStringComparer.Compare);
            Assert.Equal(new[] { "Item1", "Item2", "Item10", "Item20" }, items);
        }

        [Fact]
        public void Case_Insensitive_Primary_Ordering()
        {
            Assert.True(NaturalStringComparer.Compare("apple", "Banana") < 0);
            Assert.True(NaturalStringComparer.Compare("BANANA", "apple") > 0);
        }

        [Fact]
        public void Leading_Zeros_Compare_Equal_Numeric_Then_Stable()
        {
            // 数値としては等価。先頭ゼロが少ない方を先に。
            Assert.True(NaturalStringComparer.Compare("1", "01") < 0);
            Assert.Equal(0, NaturalStringComparer.Compare("007", "007"));
        }

        [Fact]
        public void Embedded_Numbers_Beyond_Long_Range()
        {
            // int/long にパースせず桁で比較するため巨大数でも破綻しない。
            var items = new List<string>
            {
                "v99999999999999999999",
                "v100000000000000000000",
                "v9",
            };
            items.Sort(NaturalStringComparer.Compare);
            Assert.Equal(
                new[] { "v9", "v99999999999999999999", "v100000000000000000000" },
                items);
        }
    }
}
