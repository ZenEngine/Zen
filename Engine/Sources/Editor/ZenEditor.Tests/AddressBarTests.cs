using System.Collections.Generic;
using Xunit;
using ZenEditor.ContentBrowser.ViewModels;
using ZenEditor.ContentBrowser.Views;
using ZenEditor.Core.Assets;

namespace ZenEditor.Tests
{
    /// <summary>コンテンツブラウザのアドレスバー: パス正規化/解決とパンくずオーバーフロー計算(純ロジック)。</summary>
    public class AddressBarTests
    {
        // ===== Normalize =====

        [Theory]
        [InlineData(null, "/")]
        [InlineData("", "/")]
        [InlineData("   ", "/")]
        [InlineData("/", "/")]
        [InlineData("Game/Props", "/Game/Props")]
        [InlineData("\\Game\\Props\\", "/Game/Props")]
        [InlineData("//Game///Props//", "/Game/Props")]
        [InlineData("  /Game/ Props /  ", "/Game/Props")]
        public void Normalize_CanonicalizesSeparatorsAndEdges(string? input, string expected)
        {
            Assert.Equal(expected, AddressPath.Normalize(input));
        }

        // ===== Resolve =====

        private static readonly Dictionary<string, List<ContentItem>> Folders = new()
        {
            ["/"] = new() { F("/Game"), F("/Engine") },
            ["/Game"] = new() { F("/Game/Props") },
            ["/Game/Props"] = new() { F("/Game/Props/Chairs") },
            ["/Game/Props/Chairs"] = new(),
            ["/Engine"] = new(),
        };

        private static readonly Dictionary<string, List<ContentItem>> Items = new()
        {
            ["/Game/Props"] = new() { F("/Game/Props/Chairs"), A("/Game/Props/Table.znasset") },
        };

        private static ContentItem F(string p) => new(Name(p), p, ContentItemKind.Folder);
        private static ContentItem A(string p) => new(Name(p), p, ContentItemKind.Asset);
        private static string Name(string p) => p.Substring(p.LastIndexOf('/') + 1);
        private static IReadOnlyList<ContentItem> ChildrenOf(string p) => Folders.TryGetValue(p, out var l) ? l : new List<ContentItem>();
        private static IReadOnlyList<ContentItem> ItemsOf(string p) => Items.TryGetValue(p, out var l) ? l : ChildrenOf(p);

        [Fact]
        public void Resolve_Root()
        {
            var r = AddressPath.Resolve("/", ChildrenOf, ItemsOf);
            Assert.NotNull(r);
            Assert.Equal("/", r!.FolderPath);
            Assert.Null(r.AssetPath);
        }

        [Fact]
        public void Resolve_ExistingFolder_CaseInsensitive_ReturnsActualCasing()
        {
            var r = AddressPath.Resolve("/game/PROPS/chairs", ChildrenOf, ItemsOf);
            Assert.NotNull(r);
            Assert.Equal("/Game/Props/Chairs", r!.FolderPath);
            Assert.Null(r.AssetPath);
        }

        [Fact]
        public void Resolve_MissingFolder_ReturnsNull()
        {
            Assert.Null(AddressPath.Resolve("/Game/Nope", ChildrenOf, ItemsOf));
            Assert.Null(AddressPath.Resolve("/Game/Nope/Props", ChildrenOf, ItemsOf));
        }

        [Fact]
        public void Resolve_AssetPath_ReturnsParentFolderAndAsset()
        {
            var r = AddressPath.Resolve("/Game/Props/table.znasset", ChildrenOf, ItemsOf);
            Assert.NotNull(r);
            Assert.Equal("/Game/Props", r!.FolderPath);
            Assert.Equal("/Game/Props/Table.znasset", r.AssetPath);
        }

        // ===== Overflow =====

        [Fact]
        public void ComputeHiddenCount_AllFit_HidesNothing()
        {
            Assert.Equal(0, BreadcrumbPanel.ComputeHiddenCount(new double[] { 50, 50, 50 }, 200, 20));
            Assert.Equal(0, BreadcrumbPanel.ComputeHiddenCount(new double[0], 10, 20));
        }

        [Fact]
        public void ComputeHiddenCount_HidesFromRootSide_ReservingOverflowButton()
        {
            // 合計 150 > 120。« の 20 を引いた 100 に末尾から詰める: 50+50=100 → 2 個表示、1 個隠す。
            Assert.Equal(1, BreadcrumbPanel.ComputeHiddenCount(new double[] { 50, 50, 50 }, 120, 20));
            // 110 → 90 に詰める: 末尾 50 のみ → 2 個隠す。
            Assert.Equal(2, BreadcrumbPanel.ComputeHiddenCount(new double[] { 50, 50, 50 }, 110, 20));
        }

        [Fact]
        public void ComputeHiddenCount_AlwaysKeepsLastSegment()
        {
            Assert.Equal(2, BreadcrumbPanel.ComputeHiddenCount(new double[] { 50, 50, 300 }, 100, 20));
        }
    }
}
