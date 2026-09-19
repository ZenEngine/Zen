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
        private static AssetManager Manager() => Manager(out _);

        private static AssetManager Manager(out AssetSessionRegistry sessions)
        {
            var mount = new ContentMount(new List<PathPair>());
            var db = new ContentDatabase(mount, new ManagedDirectoryEnumerator(), sync: null);
            sessions = new AssetSessionRegistry();
            return new(new AssetSerializer(new AssetTypeRegistry()), db, mount, db, sessions);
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

        // プロパティ編集の自動 dirty(ObservableObject 観測)。セッションが無い単純アセットは id 索引が真実。
        [Fact]
        public void PropertyEdit_MarksDirty_WithoutSession()
        {
            var manager = Manager();
            AssetId id = AssetId.New();
            var texture = new Texture2DAsset();
            manager.Register(id, texture);
            Assert.False(manager.IsDirty(id));

            texture.Compression = TextureCompression.NormalMap;

            Assert.True(manager.IsDirty(id));
        }

        // 同 id の差し替え(リインポート/同時ロードの合流): 観測(PropertyChanged 購読)は新インスタンスへ
        // 張り替わり、旧インスタンスの編集はもう dirty を立てない(旧実装は張り替え漏れで両方壊れていた)。
        [Fact]
        public void Register_SameIdReplace_RewiresDirtyObservation()
        {
            var manager = Manager();
            AssetId id = AssetId.New();
            var first = new Texture2DAsset();
            var second = new Texture2DAsset();
            manager.Register(id, first);
            manager.Register(id, second);

            first.Compression = TextureCompression.NormalMap; // 破棄済みインスタンスの編集
            Assert.False(manager.IsDirty(id));

            second.Compression = TextureCompression.PackedMask; // 現行インスタンスの編集
            Assert.True(manager.IsDirty(id));
            Assert.True(manager.TryGet(new AssetHandle<Texture2DAsset>(id), out Texture2DAsset cached));
            Assert.Same(second, cached);
        }

        // dirty の真実はセッション。レジストリ登録に応じて AssetManager が id 索引(バッジ用ミラー)を
        // 自動配線する(以前は SceneService が手で橋渡ししていた)。
        [Fact]
        public void SessionDirty_MirrorsIntoIdIndex_ViaRegistryWiring()
        {
            var manager = Manager(out AssetSessionRegistry sessions);
            var asset = new LevelAsset();
            AssetId id = AssetId.New();
            asset.SetAssetId(id);
            var session = new AssetSession<LevelAsset>(asset);
            sessions.Register(session);

            session.MarkDirty();
            Assert.True(manager.IsDirty(id));

            session.MarkSaved();
            Assert.False(manager.IsDirty(id));

            // 解除後は配線が外れる(ミラーはもう追随しない)。
            sessions.Unregister(id);
            session.MarkDirty();
            Assert.False(manager.IsDirty(id));
        }

        // セッションが開いているアセットのプロパティ編集は、id 索引でなくセッションへ流れる
        // (真実の一元化。ミラーは配線経由で追随する)。
        [Fact]
        public void PropertyEdit_RoutesToSession_WhenSessionOpen()
        {
            var manager = Manager(out AssetSessionRegistry sessions);
            AssetId id = AssetId.New();
            var texture = new Texture2DAsset();
            manager.Register(id, texture);
            var session = new AssetSession<Texture2DAsset>(texture);
            sessions.Register(session);

            texture.Compression = TextureCompression.NormalMap;

            Assert.True(session.IsDirty);    // 真実はセッション
            Assert.True(manager.IsDirty(id)); // ミラーも追随
        }

        // SaveAsync を経ない直書き(その場リインポート等)の事後処理: キャッシュ差し替え + dirty 解除 +
        // Saved 発火(ホットリロード起点)。
        [Fact]
        public void NotifyExternalOverwrite_ReplacesCache_ClearsDirty_AndRaisesSaved()
        {
            var manager = Manager();
            AssetId id = AssetId.New();
            var original = new Texture2DAsset();
            manager.Register(id, original);
            original.Compression = TextureCompression.NormalMap;
            Assert.True(manager.IsDirty(id));

            AssetId? saved = null;
            manager.Saved += x => saved = x;
            var reimported = new Texture2DAsset();
            manager.NotifyExternalOverwrite(id, reimported);

            Assert.Equal(id, saved);
            Assert.False(manager.IsDirty(id));
            Assert.True(manager.TryGet(new AssetHandle<Texture2DAsset>(id), out Texture2DAsset cached));
            Assert.Same(reimported, cached);

            original.Compression = TextureCompression.PackedMask; // 旧インスタンスはもう観測されない
            Assert.False(manager.IsDirty(id));
        }

        // 未ロードの id への外部上書き通知はキャッシュを増やさない(dirty 解除と Saved のみ)。
        [Fact]
        public void NotifyExternalOverwrite_DoesNotPopulateCache_WhenNotLoaded()
        {
            var manager = Manager();
            AssetId id = AssetId.New();

            manager.NotifyExternalOverwrite(id, new Texture2DAsset());

            Assert.False(manager.TryGetUntyped(new AssetHandle(id), out _));
        }

        // 同 id の同時ロードは 1 本に合流し、単一インスタンスへ収束する。収束後のインスタンスが
        // 観測されている(旧実装は 2 本目の Register が購読されず、編集しても dirty が立たなかった)。
        [Fact]
        public async Task LoadAssetAsync_ConcurrentSameId_ConvergesToOneObservedInstance()
        {
            string root = Path.Combine(Path.GetTempPath(), "ZenLoadTests_" + Guid.NewGuid().ToString("N"));
            Directory.CreateDirectory(root);
            try
            {
                var types = new AssetTypeRegistry();
                types.RegisterType(new AssetTypeDescriptor { Type = typeof(Texture2DAsset), DisplayName = "Texture" });
                var serializer = new AssetSerializer(types);

                var mount = new ContentMount(new List<PathPair> { new() { RootPath = "/T", ContentPath = root } });
                var db = new ContentDatabase(mount, new ManagedDirectoryEnumerator(), sync: null);

                AssetId id = AssetId.New();
                File.WriteAllBytes(Path.Combine(root, "tex.znasset"),
                    serializer.Write(new Texture2DAsset(), id, editorMetadata: null));
                await db.ScanAsync();

                var manager = new AssetManager(serializer, db, mount, db, new AssetSessionRegistry());
                AssetId typed = id;

                Task<AssetHandle<Texture2DAsset>> first = manager.LoadAssetAsync<Texture2DAsset>(typed);
                Task<AssetHandle<Texture2DAsset>> second = manager.LoadAssetAsync<Texture2DAsset>(typed);
                AssetHandle<Texture2DAsset>[] handles = await Task.WhenAll(first, second);

                Assert.True(manager.TryGet(handles[0], out Texture2DAsset a));
                Assert.True(manager.TryGet(handles[1], out Texture2DAsset b));
                Assert.Same(a, b); // 合流: 1 インスタンスに収束

                a.Compression = TextureCompression.NormalMap;
                Assert.True(manager.IsDirty(id)); // 収束後のインスタンスが観測されている
            }
            finally
            {
                Directory.Delete(root, recursive: true);
            }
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
                    new AssetFileHeader { AssetId = id, AssetTypeId = new AssetTypeId(1), SchemaVersion = 1 },
                    ReadOnlySpan<byte>.Empty);
                await db.ScanAsync();

                var sessions = new AssetSessionRegistry();
                var manager = new AssetManager(new AssetSerializer(new AssetTypeRegistry()), db, mount, db, sessions);

                var world = new LevelAsset { Name = "Saved" };
                world.SetAssetId(id); // id の正本は Asset(通常はロード時に設定)
                var session = new AssetSession<LevelAsset>(world);
                sessions.Register(session); // 保存は asset の id でセッションを引き当てるので登録が要る
                session.MarkDirty();
                Assert.True(session.IsDirty);
                Assert.True(manager.IsDirty(id)); // 登録済みセッションの dirty は id 索引へ自動ミラー

                await manager.SaveAsync(session.Asset); // 公開 API は asset を渡す

                Assert.False(session.IsDirty); // 保存後に MarkSaved 済み
                Assert.False(manager.IsDirty(id));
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
