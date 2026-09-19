using System.Threading.Tasks;
using Avalonia.Headless.XUnit;
using Avalonia.Media.Imaging;
using Xunit;
using ZenEditor.Core.Assets;
using ZenEditor.MaterialEditor.ViewModels;
using ZenEditor.Material.Model.Nodes;
using ZenEditor.AssetTools;

namespace ZenEditor.UITests
{
    /// <summary>
    /// Texture Sample ノード VM が、選択テクスチャの AssetId で共有 IThumbnailService に問い合わせること、
    /// および未選択ではサムネ無し("No Texture")になることの検証。
    /// </summary>
    public class TextureNodeThumbnailTests
    {
        private sealed class FakeThumbnails : IThumbnailService
        {
            public AssetId? Requested;
            public int Calls;

            public Task<Bitmap?> GetAsync(AssetId id)
            {
                Requested = id;
                Calls++;
                return Task.FromResult<Bitmap?>(null); // デコードはしない(配線のみ検証)
            }

            public void Invalidate(AssetId id) { }

            public event System.Action<AssetId>? Invalidated { add { } remove { } } // テストでは通知不要
        }

        [AvaloniaFact]
        public void SelectingTexture_RequestsThumbnailForThatAssetId()
        {
            AssetId texId = AssetId.New();
            var node = new TextureSampleNode { Texture = new HardAssetId<Texture2DAsset>(texId) };
            var fake = new FakeThumbnails();

            _ = new TextureSampleNodeViewModel(node, fake);

            Assert.Equal(texId, fake.Requested); // ノードの AssetId で問い合わせ

            // Texture を差し替えると再問い合わせ(INPC 経由)。
            AssetId next = AssetId.New();
            node.Texture = new HardAssetId<Texture2DAsset>(next);
            Assert.Equal(next, fake.Requested);
            Assert.Equal(2, fake.Calls);
        }

        [AvaloniaFact]
        public void NoTexture_DoesNotRequest_AndHasNoThumbnail()
        {
            var node = new TextureSampleNode(); // Texture 未設定(Empty)
            var fake = new FakeThumbnails();

            var vm = new TextureSampleNodeViewModel(node, fake);

            Assert.Null(fake.Requested);  // 無効 id は問い合わせない
            Assert.Null(vm.Thumbnail);
            Assert.False(vm.HasThumbnail);
        }
    }
}
