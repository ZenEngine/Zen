using System.Collections.Generic;
using System.Linq;
using Avalonia.Controls;
using Avalonia.Headless.XUnit;
using Avalonia.VisualTree;
using Xunit;
using ZenEditor.AssetTools.Controls;
using ZenEditor.Core.Assets;

namespace ZenEditor.UITests
{
    /// <summary>
    /// 共有アセット一覧ウィジェット(<see cref="AssetListView"/>): タイル/行の切替で同じ項目が
    /// 別テンプレートで実体化されること、プレースホルダ行はアイコン無しであること、
    /// アセットピッカーの候補が行モードの <see cref="AssetListView"/> で出ること。
    /// </summary>
    public sealed class AssetListViewTests
    {
        private sealed class FakeRegistry : IAssetRegistry
        {
            public List<AssetRecord> Records { get; } = new();
            public IEnumerable<AssetRecord> Enumerate() => Records;
            public bool TryGetAsset(string virtualPath, out AssetRecord record)
            {
                record = Records.FirstOrDefault(r => r.Path == virtualPath);
                return record.Path != null;
            }
            public bool TryGetAsset(AssetId id, out AssetRecord record)
            {
                record = Records.FirstOrDefault(r => r.AssetId == id);
                return record.Path != null;
            }
        }

        private static (FakeRegistry Registry, AssetListItem[] Items) Build()
        {
            var registry = new FakeRegistry();
            registry.Records.Add(new AssetRecord("/Game/A/M_Wall.znasset", AssetId.New(), new AssetTypeId(1)));
            registry.Records.Add(new AssetRecord("/Game/B/T_Wall.znasset", AssetId.New(), new AssetTypeId(2)));
            return (registry, registry.Records.Select(r => AssetListItem.FromRecord(r)).ToArray());
        }

        private static Window Show(Control content)
        {
            var window = new Window { Width = 400, Height = 300, Content = content };
            window.Show();
            window.UpdateLayout();
            return window;
        }

        [AvaloniaFact]
        public void TilesAndRows_RealizeSameItemsWithDifferentTemplates()
        {
            (FakeRegistry registry, AssetListItem[] items) = Build();
            var list = new AssetListView { Registry = registry, ItemsSource = items, ViewMode = AssetListViewMode.Tiles };
            Window window = Show(list);

            Assert.Contains("tiles", list.Classes);
            Assert.NotEmpty(list.GetVisualDescendants().OfType<ZenEditor.Controls.VirtualizingTilePanel>());
            Assert.Equal(2, list.GetVisualDescendants().OfType<AssetThumbnail>().Count());
            Assert.Equal(items.Select(i => i.Name),
                list.GetVisualDescendants().OfType<TextBlock>().Select(t => t.Text)
                    .Where(t => t != null && (t.StartsWith("M_") || t.StartsWith("T_"))));

            list.ViewMode = AssetListViewMode.Rows;
            window.UpdateLayout();

            Assert.Contains("rows", list.Classes);
            Assert.Empty(list.GetVisualDescendants().OfType<ZenEditor.Controls.VirtualizingTilePanel>());
            Assert.Equal(2, list.GetVisualDescendants().OfType<AssetThumbnail>().Count());
            // 行モードは共有の行(AssetRow): 2 行目に型 · 場所(既定 ShowPathInRows = true)。
            Assert.Equal(2, list.GetVisualDescendants().OfType<AssetRow>().Count());
            Assert.Contains(list.GetVisualDescendants().OfType<TextBlock>(), t => t.Text != null && t.Text.EndsWith("/Game/A"));
            window.Close();
        }

        [AvaloniaFact]
        public void PlaceholderRow_HasNoIcon()
        {
            AssetListItem none = AssetListItem.Placeholder("(None)");
            Assert.True(none.IsPlaceholder);
            Assert.False(none.HasIcon);
            Assert.Null(none.Tooltip);
            Assert.False(none.Id.IsValid);
        }

        [AvaloniaFact]
        public void AssetPickerButton_ListsCandidatesInRowMode()
        {
            (FakeRegistry registry, _) = Build();
            var picker = new AssetPickerButton { Registry = registry };
            Window window = Show(picker);

            picker.RaiseEvent(new Avalonia.Interactivity.RoutedEventArgs(Button.ClickEvent));
            AssetListView list = picker.Flyout is Avalonia.Controls.Flyout flyout
                ? ((Panel)flyout.Content!).Children.OfType<AssetListView>().Single()
                : throw new Xunit.Sdk.XunitException("flyout missing");

            Assert.Equal(AssetListViewMode.Rows, list.ViewMode);
            var rows = list.ItemsSource!.Cast<AssetListItem>().ToArray();
            Assert.Equal(3, rows.Length);            // (None) + 2 件
            Assert.True(rows[0].IsPlaceholder);
            Assert.Equal(new[] { "M_Wall", "T_Wall" }, rows.Skip(1).Select(r => r.Name));

            list.SelectedItem = rows[2];
            Assert.Equal(registry.Records[1].AssetId, picker.SelectedId);
            window.Close();
        }
    }
}
