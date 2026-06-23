using System.Collections.Generic;
using Xunit;
using ZenEditor.Core.Assets;

namespace ZenEditor.Tests
{
    public sealed class AssetManagerTests
    {
        [Fact]
        public void Register_ReturnsHandle_AndTryGetReturnsAsset()
        {
            var manager = new AssetManager(new AssetTypeRegistry());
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
            var manager = new AssetManager(new AssetTypeRegistry());
            var handle = new AssetHandle<WorldAsset>(AssetId.New());

            Assert.Throws<KeyNotFoundException>(() => manager.Get(handle));
        }

        [Fact]
        public void TryGet_ReturnsFalse_WhenTypeDoesNotMatch()
        {
            var manager = new AssetManager(new AssetTypeRegistry());
            AssetId id = AssetId.New();
            manager.Register(id, new WorldAsset());

            Assert.False(manager.TryGet(new AssetHandle<Texture2DAsset>(id), out _));
        }
    }
}
