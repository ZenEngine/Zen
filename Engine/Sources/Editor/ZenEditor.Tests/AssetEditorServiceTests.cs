using System;
using System.Threading.Tasks;
using Xunit;
using ZenEditor.Core.Assets;
using ZenEditor.Extensibility;

namespace ZenEditor.Tests
{
    public class AssetEditorServiceTests
    {
        private sealed class RecordingProvider : IAssetEditorProvider
        {
            public RecordingProvider(Type type) => AssetType = type;
            public Type AssetType { get; }
            public int OpenCount { get; private set; }
            public Task OpenAsync(AssetEditorRequest request)
            {
                OpenCount++;
                return Task.CompletedTask;
            }
        }

        private static AssetEditorRequest Req(Type type) =>
            new() { VirtualPath = "/Assets/x.znasset", AssetType = type };

        [Fact]
        public async Task OpenAsset_NoProvider_DoesNothing()
        {
            var svc = new AssetEditorService();
            Assert.False(svc.CanOpen(Req(typeof(Texture2DAsset))));
            await svc.OpenAssetAsync(Req(typeof(Texture2DAsset))); // 例外なし
        }

        [Fact]
        public async Task OpenAsset_DispatchesByAssetType()
        {
            var svc = new AssetEditorService();
            var tex = new RecordingProvider(typeof(Texture2DAsset));
            svc.RegisterProvider(tex);

            Assert.True(svc.CanOpen(Req(typeof(Texture2DAsset))));
            await svc.OpenAssetAsync(Req(typeof(Texture2DAsset)));
            Assert.Equal(1, tex.OpenCount);
        }

        [Fact]
        public async Task OpenAsset_DifferentType_NotInvoked()
        {
            var svc = new AssetEditorService();
            var tex = new RecordingProvider(typeof(Texture2DAsset));
            svc.RegisterProvider(tex);

            await svc.OpenAssetAsync(Req(typeof(LevelAsset))); // 別型 → フォールバック無しなので何も起きない
            Assert.Equal(0, tex.OpenCount);
        }

        [Fact]
        public async Task Fallback_HandlesTypesWithoutEditor()
        {
            var svc = new AssetEditorService();
            var fallback = new RecordingProvider(typeof(object));
            var tex = new RecordingProvider(typeof(Texture2DAsset));
            svc.RegisterFallback(fallback);
            svc.RegisterProvider(tex);

            await svc.OpenAssetAsync(Req(typeof(LevelAsset)));      // 型別なし → フォールバック
            await svc.OpenAssetAsync(Req(typeof(Texture2DAsset)));  // 型別あり → そちら

            Assert.Equal(1, fallback.OpenCount);
            Assert.Equal(1, tex.OpenCount);
        }

        [Fact]
        public async Task SameType_LaterRegistrationReplaces()
        {
            var svc = new AssetEditorService();
            var first = new RecordingProvider(typeof(Texture2DAsset));
            var second = new RecordingProvider(typeof(Texture2DAsset));
            svc.RegisterProvider(first);
            svc.RegisterProvider(second);

            await svc.OpenAssetAsync(Req(typeof(Texture2DAsset)));

            Assert.Equal(0, first.OpenCount);
            Assert.Equal(1, second.OpenCount);
        }
    }
}
