using System;
using System.Collections.Generic;
using System.IO;
using System.Threading.Tasks;
using Xunit;
using ZenEditor.Core;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;

namespace ZenEditor.Tests
{
    public sealed class AssetManagerTests
    {
        // load-by-id を使わないテスト向け。空レジストリ/空マウントで十分(キャッシュ/型チェックのみ検証)。
        private static AssetManager Manager()
        {
            var mount = new ContentMount(new List<PathPair>());
            var db = new ContentDatabase(mount, new ManagedDirectoryEnumerator(), sync: null);
            return new(new AssetTypeRegistry(), db, mount, db, new AssetSessionRegistry());
        }

        [Fact]
        public void Register_ReturnsHandle_AndTryGetReturnsAsset()
        {
            var manager = Manager();
            var asset = new LevelAsset();
            AssetId id = AssetId.New();

            AssetHandle<LevelAsset> handle = manager.Register(id, asset);

            Assert.Equal(id, handle.Id);
            Assert.True(manager.TryGet(handle, out LevelAsset loaded));
            Assert.Same(asset, loaded);
        }

        [Fact]
        public void Get_Throws_WhenHandleIsNotRegistered()
        {
            var manager = Manager();
            var handle = new AssetHandle<LevelAsset>(AssetId.New());

            Assert.Throws<KeyNotFoundException>(() => manager.Get(handle));
        }

        [Fact]
        public void TryGet_ReturnsFalse_WhenTypeDoesNotMatch()
        {
            var manager = Manager();
            AssetId id = AssetId.New();
            manager.Register(id, new LevelAsset());

            Assert.False(manager.TryGet(new AssetHandle<Texture2DAsset>(id), out _));
        }

        // 型に依らない保存: セッションを渡すと id で保存先を引き、上書きして dirty を解除する。
        [Fact]
        public async Task SaveAsync_OverwritesAssetFile_AndClearsSessionDirty()
        {
            string root = Path.Combine(Path.GetTempPath(), "ZenSaveTests_" + Guid.NewGuid().ToString("N"));
            Directory.CreateDirectory(root);
            try
            {
                var mount = new ContentMount(new List<PathPair> { new() { RootPath = "/T", ContentPath = root } });
                var db = new ContentDatabase(mount, new ManagedDirectoryEnumerator(), sync: null);

                // 既存アセットを用意して索引へ載せる(id → 保存先パスの解決に必要)。
                AssetId id = AssetId.New();
                AssetFile.Save(Path.Combine(root, "scene.znasset"),
                    new AssetFileHeader { AssetId = id, AssetTypeId = 1, SchemaVersion = 1 },
                    ReadOnlySpan<byte>.Empty);
                await db.ScanAsync();

                var sessions = new AssetSessionRegistry();
                var manager = new AssetManager(new AssetTypeRegistry(), db, mount, db, sessions);

                var world = new LevelAsset { Name = "Saved" };
                world.SetAssetId(id); // id の正本は Asset(通常はロード時に設定)
                var session = new AssetSession<LevelAsset>(world);
                sessions.Register(session); // 保存は asset の id でセッションを引き当てるので登録が要る
                session.MarkDirty();
                Assert.True(session.IsDirty);

                await manager.SaveAsync(session.Asset); // 公開 API は asset を渡す

                Assert.False(session.IsDirty); // 保存後に MarkSaved 済み
                Assert.True(AssetFile.TryReadHeader(Path.Combine(root, "scene.znasset"), out AssetFileHeader saved));
                Assert.Equal(id, saved.AssetId); // 同じ id で上書きされている
            }
            finally
            {
                Directory.Delete(root, recursive: true);
            }
        }
    }
}
