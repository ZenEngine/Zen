using System.Collections.Generic;
using Xunit;
using ZenEditor.ContentBrowser.ViewModels;

namespace ZenEditor.Tests
{
    /// <summary>型フィルタの意味: 「チェックした型だけ表示」「未チェックは全表示」「フォルダは常に表示」。</summary>
    public class AssetTypeFilterTests
    {
        private static readonly AssetTypeId Texture = new AssetTypeId(111);
        private static readonly AssetTypeId Mesh = new AssetTypeId(222);

        [Fact]
        public void NothingChecked_ShowsEverything()
        {
            var none = new HashSet<AssetTypeId>();
            Assert.True(AssetViewModel.PassesTypeFilter(none, isFolder: false, Texture));
            Assert.True(AssetViewModel.PassesTypeFilter(none, isFolder: false, Mesh));
        }

        [Fact]
        public void Checked_ShowsOnlyThatType()
        {
            var selected = new HashSet<AssetTypeId> { Texture };
            Assert.True(AssetViewModel.PassesTypeFilter(selected, isFolder: false, Texture));  // チェックした型 → 表示
            Assert.False(AssetViewModel.PassesTypeFilter(selected, isFolder: false, Mesh));   // 別の型 → 非表示
        }

        [Fact]
        public void Folders_AlwaysShown()
        {
            var selected = new HashSet<AssetTypeId> { Texture };
            Assert.True(AssetViewModel.PassesTypeFilter(selected, isFolder: true, AssetTypeId.None));
        }
    }
}
