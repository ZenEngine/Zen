using System.Collections.Generic;
using Xunit;
using ZenEditor.Core;
using ZenEditor.Core.Assets;

namespace ZenEditor.Tests
{
    public sealed class AssetManagerTests
    {
        // load-by-id を使わないテスト向け。空レジストリ/空マウントで十分(キャッシュ/型チェックのみ検証)。
        private static AssetManager Manager()
        {
            var mount = new ContentMount(new List<PathPair>());
            return new(new AssetTypeRegistry(),
                new ContentDatabase(mount, new ManagedDirectoryEnumerator(), sync: null),
                mount);
        }

        [Fact]
        public void Register_ReturnsHandle_AndTryGetReturnsAsset()
        {
            var manager = Manager();
            var asset = new WorldAsset();
            AssetId id = AssetId.New();

            AssetHandle<WorldAsset> handle = manager.Register(id, asset);

            Assert.Equal(id, handle.Id);
            Assert.True(manager.TryGet(handle, out WorldAsset loaded));
            Assert.Same(asset, loaded);
        }

        [Fact]
        public void Get_Throws_WhenHandleIsNotRegistered()
        {
            var manager = Manager();
            var handle = new AssetHandle<WorldAsset>(AssetId.New());

            Assert.Throws<KeyNotFoundException>(() => manager.Get(handle));
        }

        [Fact]
        public void TryGet_ReturnsFalse_WhenTypeDoesNotMatch()
        {
            var manager = Manager();
            AssetId id = AssetId.New();
            manager.Register(id, new WorldAsset());

            Assert.False(manager.TryGet(new AssetHandle<Texture2DAsset>(id), out _));
        }
    }
}
