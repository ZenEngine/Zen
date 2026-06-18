using Xunit;
using ZenEditor.Extensibility;

namespace ZenEditor.Tests
{
    public class AssetEditorServiceTests
    {
        private sealed class RecordingProvider : IAssetEditorProvider
        {
            private readonly string? _ext;
            public int OpenCount { get; private set; }

            public RecordingProvider(string? ext) => _ext = ext;

            public bool CanHandle(AssetEditorRequest request) =>
                _ext == null || request.Extension == _ext;

            public void Open(AssetEditorRequest request) => OpenCount++;
        }

        private static AssetEditorRequest Req(string ext) =>
            new() { VirtualPath = "/Assets/x" + ext, Extension = ext };

        [Fact]
        public void OpenAsset_NoProvider_DoesNothing()
        {
            var svc = new AssetEditorService();
            Assert.False(svc.CanOpen(Req(".png")));
            svc.OpenAsset(Req(".png")); // 例外なし
        }

        [Fact]
        public void OpenAsset_DispatchesToMatchingProvider()
        {
            var svc = new AssetEditorService();
            var png = new RecordingProvider(".png");
            svc.RegisterProvider(png);

            Assert.True(svc.CanOpen(Req(".png")));
            svc.OpenAsset(Req(".png"));
            Assert.Equal(1, png.OpenCount);
        }

        [Fact]
        public void OpenAsset_NonMatchingProvider_NotInvoked()
        {
            var svc = new AssetEditorService();
            var png = new RecordingProvider(".png");
            svc.RegisterProvider(png);

            svc.OpenAsset(Req(".fbx"));
            Assert.Equal(0, png.OpenCount);
        }

        [Fact]
        public void LaterRegisteredProvider_TakesPrecedence()
        {
            var svc = new AssetEditorService();
            var fallback = new RecordingProvider(null); // 何でも処理する既定
            var specific = new RecordingProvider(".png");
            svc.RegisterProvider(fallback);
            svc.RegisterProvider(specific);

            svc.OpenAsset(Req(".png"));

            Assert.Equal(1, specific.OpenCount);
            Assert.Equal(0, fallback.OpenCount);
        }

        [Fact]
        public void Fallback_HandlesUnmatchedType()
        {
            var svc = new AssetEditorService();
            var fallback = new RecordingProvider(null);
            var specific = new RecordingProvider(".png");
            svc.RegisterProvider(fallback);
            svc.RegisterProvider(specific);

            svc.OpenAsset(Req(".fbx")); // specific 非対応 → fallback

            Assert.Equal(1, fallback.OpenCount);
        }
    }
}
