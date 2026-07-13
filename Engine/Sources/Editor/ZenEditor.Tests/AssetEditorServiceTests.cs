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

        private sealed class ExtensionRecordingProvider : IAssetEditorProvider
        {
            public ExtensionRecordingProvider(string extension) => Extension = extension;
            public Type? AssetType => null;
            public string? Extension { get; }
            public int OpenCount { get; private set; }
            public Task OpenAsync(AssetEditorRequest request)
            {
                OpenCount++;
                return Task.CompletedTask;
            }
        }

        private static AssetEditorRequest Req(Type type) =>
            new() { VirtualPath = "/Assets/x.znasset", AssetType = type };

        private static AssetEditorRequest FileReq(string extension) =>
            new() { VirtualPath = "/Scripts/Foo" + extension, Extension = extension, AssetType = null };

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

        // ヘッダ型を持たない生ファイル(.cs 等)は拡張子キーで振り分ける。
        [Fact]
        public async Task OpenAsset_DispatchesByExtension_WhenNoAssetType()
        {
            var svc = new AssetEditorService();
            var script = new ExtensionRecordingProvider(".cs");
            svc.RegisterProvider(script);

            Assert.True(svc.CanOpen(FileReq(".cs")));
            await svc.OpenAssetAsync(FileReq(".cs"));
            Assert.Equal(1, script.OpenCount);

            await svc.OpenAssetAsync(FileReq(".txt")); // 未登録拡張子 → フォールバック無しなので何も起きない
            Assert.Equal(1, script.OpenCount);
        }

        // 解決順: CLR 型 → 拡張子 → フォールバック(型が解決できた .znasset は拡張子より型を優先)。
        [Fact]
        public async Task TypeDispatch_TakesPrecedence_OverExtension()
        {
            var svc = new AssetEditorService();
            var byType = new RecordingProvider(typeof(Texture2DAsset));
            var byExt = new ExtensionRecordingProvider(".znasset");
            svc.RegisterProvider(byType);
            svc.RegisterProvider(byExt);

            await svc.OpenAssetAsync(new AssetEditorRequest
            {
                VirtualPath = "/Assets/x.znasset",
                Extension = ".znasset",
                AssetType = typeof(Texture2DAsset),
            });

            Assert.Equal(1, byType.OpenCount);
            Assert.Equal(0, byExt.OpenCount);
        }

        [Fact]
        public async Task ExtensionDispatch_BeatsFallback()
        {
            var svc = new AssetEditorService();
            var fallback = new RecordingProvider(typeof(object));
            var script = new ExtensionRecordingProvider(".cs");
            svc.RegisterFallback(fallback);
            svc.RegisterProvider(script);

            await svc.OpenAssetAsync(FileReq(".cs"));

            Assert.Equal(1, script.OpenCount);
            Assert.Equal(0, fallback.OpenCount);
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
