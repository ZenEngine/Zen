using System;
using System.Linq;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Headless.XUnit;
using Avalonia.Media;
using Avalonia.Media.Imaging;
using Avalonia.VisualTree;
using Xunit;
using ZenEditor.AssetTools;
using ZenEditor.AssetTools.Controls;
using ZenEditor.ContentBrowser.ViewModels;
using ZenEditor.Core.Assets;

namespace ZenEditor.UITests;

public sealed class ContentBrowserIconTests
{
    [AvaloniaFact]
    public void BuiltinIcons_HaveDistinctCachedImages_AndSharedCanvas()
    {
        string[] names = { "Biome", "DataTable", "Prefab", "Sequence", "Level", "Terrain", "Effect" };
        IImage[] icons = names.Select(n => AssetTypeIcons.Resolve(AssetTypeId.Hash("Zen." + n))).ToArray();
        Assert.Equal(7, icons.Distinct().Count());
        foreach (var pair in names.Zip(icons))
        {
            Assert.NotSame(AssetTypeIcons.Document, pair.Second);
            Assert.Equal(new Size(24, 24), pair.Second.Size);
            Assert.Same(pair.Second, AssetTypeIcons.Resolve(AssetTypeId.Hash("Zen." + pair.First)));
        }
        Assert.Same(AssetTypeIcons.Document, AssetTypeIcons.Resolve(AssetTypeId.Hash("Plugin.Unknown")));
    }

    [AvaloniaFact]
    public void Thumbnail_PrioritizesRealImage_AndRestoresFallbackWhenCleared()
    {
        using var bitmap = new WriteableBitmap(new PixelSize(4, 4), new Vector(96, 96));
        var thumb = new AssetThumbnail { FallbackIcon = AssetTypeIcons.Folder, ImageSize = 24 };
        var window = new Window { Content = thumb, Width = 100, Height = 100 };
        window.Show();
        try
        {
            Avalonia.Controls.Image icon = thumb.GetVisualDescendants().OfType<Avalonia.Controls.Image>().Single(i => i.Name == AssetThumbnail.PartFallbackIcon);
            TextBlock glyph = thumb.GetVisualDescendants().OfType<TextBlock>().Single(i => i.Name == AssetThumbnail.PartGlyph);
            Assert.True(icon.IsEffectivelyVisible);
            Assert.False(glyph.IsVisible);
            Assert.Same(AssetTypeIcons.Folder, icon.Source);

            thumb.Source = bitmap;
            Assert.True(thumb.HasThumbnail);
            Assert.False(icon.IsEffectivelyVisible);
            Assert.False(glyph.IsVisible);

            thumb.Source = null;
            Assert.True(icon.IsEffectivelyVisible);
            thumb.FallbackIcon = null;
            Assert.False(icon.IsVisible);
            Assert.True(glyph.IsVisible);
        }
        finally { window.Close(); }
    }

    [AvaloniaFact]
    public void FoldersAndFavorites_UseSameIconsInTreeAndBrowser_ExpansionNotifies()
    {
        var folder = new ContentItem("/Game/World", "World", ContentItemKind.Folder);
        var tree = new TreeItem(folder, _ => Array.Empty<ContentItem>(), _ => false);
        var item = new AssetViewItem(folder);
        Assert.Same(AssetTypeIcons.Folder, item.FallbackIcon);
        Assert.Same(item.FallbackIcon, tree.Icon);
        bool notified = false;
        tree.PropertyChanged += (_, e) => notified |= e.PropertyName == nameof(TreeItem.Icon);
        tree.IsExpanded = true;
        Assert.True(notified);
        Assert.Same(AssetTypeIcons.FolderOpen, tree.Icon);
        tree.IsExpanded = false;
        Assert.Same(AssetTypeIcons.Folder, tree.Icon);

        var favorites = new ContentItem("/Favorites", "Favorites", ContentItemKind.VirtualFolder);
        Assert.Same(AssetTypeIcons.Favorites, new AssetViewItem(favorites).FallbackIcon);
        Assert.Same(AssetTypeIcons.Favorites, new TreeItem(favorites, _ => Array.Empty<ContentItem>(), _ => false).Icon);
    }
}
