using System.Collections.Generic;
using Xunit;
using ZenEditor.ContentsBrowser.ViewModels;

namespace ZenEditor.Tests
{
    /// <summary>型フィルタの意味: 「チェックした型だけ表示」「未チェックは全表示」「フォルダは常に表示」。</summary>
    public class AssetTypeFilterTests
    {
        private const uint Texture = 111u;
        private const uint World = 222u;

        [Fact]
        public void NothingChecked_ShowsEverything()
        {
            var none = new HashSet<uint>();
            Assert.True(AssetViewModel.PassesTypeFilter(none, isFolder: false, Texture));
            Assert.True(AssetViewModel.PassesTypeFilter(none, isFolder: false, World));
        }

        [Fact]
        public void Checked_ShowsOnlyThatType()
        {
            var selected = new HashSet<uint> { Texture };
            Assert.True(AssetViewModel.PassesTypeFilter(selected, isFolder: false, Texture));  // チェックした型 → 表示
            Assert.False(AssetViewModel.PassesTypeFilter(selected, isFolder: false, World));   // 別の型 → 非表示
        }

        [Fact]
        public void Folders_AlwaysShown()
        {
            var selected = new HashSet<uint> { Texture };
            Assert.True(AssetViewModel.PassesTypeFilter(selected, isFolder: true, 0));
        }
    }
}
