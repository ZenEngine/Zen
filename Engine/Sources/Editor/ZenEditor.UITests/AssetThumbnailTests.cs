using System.Collections.Generic;
using System.Linq;
using System.Threading.Tasks;
using Avalonia.Controls;
using Avalonia.Headless.XUnit;
using Avalonia.Media;
using Avalonia.Media.Imaging;
using Avalonia.VisualTree;
using Xunit;
using ZenEditor.AssetTools;
using ZenEditor.AssetTools.Controls;
using ZenEditor.Core.Assets;
using ZenEditor.Material;

namespace ZenEditor.UITests
{
    /// <summary>
    /// AssetThumbnail(画像/グリフ + 型識別バー + 未保存バッジの共通ウィジェット)。
    /// 「画像と型色は別持ちで表示側が合成する」規約をヘッドレスで固定する。
    /// </summary>
    public sealed class AssetThumbnailTests
    {
        private sealed class FakeThumbnails : IThumbnailService
        {
            private readonly Bitmap? _bitmap;
            public FakeThumbnails(Bitmap? bitmap) => _bitmap = bitmap;
            public Task<Bitmap?> GetAsync(AssetId id) => Task.FromResult(_bitmap); // 完了済み = 同期表示
            public void Invalidate(AssetId id) { }
            public event System.Action<AssetId>? Invalidated { add { } remove { } }
        }

        private sealed class FakeAssetRegistry : IAssetRegistry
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

        private static Bitmap MakeBitmap() =>
            new WriteableBitmap(new Avalonia.PixelSize(4, 4), new Avalonia.Vector(96, 96));

        private static (Window Window, AssetThumbnail Thumb) Mount(AssetThumbnail thumb)
        {
            var window = new Window { Content = thumb, Width = 200, Height = 200 };
            window.Show();
            return (window, thumb);
        }

        private static T Part<T>(AssetThumbnail thumb, string name) where T : Control =>
            thumb.GetVisualDescendants().OfType<T>().First(c => c.Name == name);

        [AvaloniaFact]
        public void CompletedThumbnail_ShowsImage_HidesGlyph()
        {
            var thumb = new AssetThumbnail { AssetId = AssetId.New(), Thumbnails = new FakeThumbnails(MakeBitmap()) };
            Mount(thumb);

            Assert.True(thumb.HasThumbnail);
            Assert.True(Part<Avalonia.Controls.Image>(thumb, AssetThumbnail.PartImage).IsVisible);
            Assert.False(Part<TextBlock>(thumb, AssetThumbnail.PartGlyph).IsVisible);
        }

        [AvaloniaFact]
        public void NoService_ShowsGlyph()
        {
            var thumb = new AssetThumbnail { AssetId = AssetId.New(), Glyph = "📁" };
            Mount(thumb);

            Assert.False(thumb.HasThumbnail);
            TextBlock glyph = Part<TextBlock>(thumb, AssetThumbnail.PartGlyph);
            Assert.True(glyph.IsVisible);
            Assert.Equal("📁", glyph.Text);
        }

        [AvaloniaFact]
        public void ExplicitTypeColor_ShowsBar_UnlessDisabled()
        {
            var thumb = new AssetThumbnail { TypeColor = Brushes.Red };
            Mount(thumb);
            Border bar = Part<Border>(thumb, AssetThumbnail.PartTypeBar);
            Assert.True(bar.IsVisible);
            Assert.Same(Brushes.Red, thumb.EffectiveTypeColor);

            thumb.ShowTypeBar = false;
            Assert.False(bar.IsVisible);
        }

        [AvaloniaFact]
        public void TypeColor_ResolvedFromRegistryAndDescriptor()
        {
            AssetTypeId materialWireId = AssetTypeId.Hash("Zen.Material"); // 'MATL'
            var types = new AssetTypeRegistry();
            types.RegisterType(new AssetTypeDescriptor { Type = typeof(MaterialAsset), DisplayName = "Material", AccentColor = "#FF0000" });
            var registry = new FakeAssetRegistry();
            AssetId id = AssetId.New();
            registry.Records.Add(new AssetRecord("/Game/M_Wall.znasset", id, materialWireId));

            var thumb = new AssetThumbnail { Registry = registry, Types = types, AssetId = id };
            Mount(thumb);

            var brush = Assert.IsAssignableFrom<ISolidColorBrush>(thumb.EffectiveTypeColor);
            Assert.Equal(Color.Parse("#FF0000"), brush.Color);
            Assert.Same(brush, AssetTypeColors.Resolve(types, materialWireId)); // 対応表は 1 つ(キャッシュ共有)
        }

        [AvaloniaFact]
        public void Dirty_ShowsBadge_AndPseudoClass()
        {
            var thumb = new AssetThumbnail { IsDirty = true };
            Mount(thumb);

            Assert.Contains(":dirty", thumb.Classes);
            Assert.True(Part<Border>(thumb, AssetThumbnail.PartDirtyBadge).IsVisible);
            thumb.ShowDirtyBadge = false;
            Assert.False(Part<Border>(thumb, AssetThumbnail.PartDirtyBadge).IsVisible);
        }

        [AvaloniaFact]
        public void Source_BypassesLoading()
        {
            var thumb = new AssetThumbnail { Source = MakeBitmap() };
            Mount(thumb);
            Assert.True(thumb.HasThumbnail);
            thumb.Source = null;
            Assert.False(thumb.HasThumbnail);
        }
    }
}
