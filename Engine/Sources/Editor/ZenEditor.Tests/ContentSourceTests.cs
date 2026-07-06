using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Threading.Tasks;
using Xunit;
using ZenEditor.Core;
using ZenEditor.Core.Assets;

namespace ZenEditor.Tests
{
    /// <summary>content source 抽象(実FS source / お気に入り仮想 source / 集約)とお気に入り永続化の検証。</summary>
    public class ContentSourceTests : IDisposable
    {
        private readonly string _root;
        private readonly List<PathPair> _roots;

        public ContentSourceTests()
        {
            _root = Path.Combine(Path.GetTempPath(), "ZenCS_" + Guid.NewGuid().ToString("N"));
            Directory.CreateDirectory(Path.Combine(_root, "Sub"));
            File.WriteAllText(Path.Combine(_root, "a.txt"), "x");          // 非アセット(表示されない)
            File.WriteAllText(Path.Combine(_root, "tex.znasset"), "z");    // 独自アセット(表示される)
            _roots = new List<PathPair> { new() { RootPath = "/TestRoot", ContentPath = _root } };
        }

        private async Task<ContentDatabase> ScannedAsync()
        {
            var reg = new ContentDatabase(new ContentMount(_roots), new ManagedDirectoryEnumerator(), sync: null);
            await reg.ScanAsync();
            return reg;
        }

        [Fact]
        public async Task FileSystemSource_ListsFoldersAndAssets()
        {
            ContentDatabase reg = await ScannedAsync();
            var src = new FileSystemContentSource(reg, reg, new ContentMount(_roots));

            Assert.Contains(src.Roots, r => r.Path == "/TestRoot" && r.Kind == ContentItemKind.Folder);

            var items = src.GetItems("/TestRoot");
            Assert.Contains(items, i => i.Path == "/TestRoot/Sub" && i.Kind == ContentItemKind.Folder);
            Assert.Contains(items, i => i.Path == "/TestRoot/tex.znasset" && i.Kind == ContentItemKind.Asset);
            Assert.DoesNotContain(items, i => i.Path == "/TestRoot/a.txt"); // .znasset 以外は出さない

            var folders = src.GetFolders("/TestRoot");
            Assert.Contains(folders, i => i.Path == "/TestRoot/Sub");
            Assert.DoesNotContain(folders, i => i.Kind == ContentItemKind.Asset);
        }

        [Fact]
        public void FavoritesStore_AddRemoveToggle_Persists()
        {
            string file = Path.Combine(_root, "fav.json");
            var store = new FavoritesStore(file);
            store.Add("/TestRoot/Sub");
            store.Add("/TestRoot/a.txt");
            store.Add("/TestRoot/Sub"); // 重複は無視
            store.Remove("/TestRoot/a.txt");

            Assert.Equal(new[] { "/TestRoot/Sub" }, store.Paths);

            // 別インスタンスでロード → 往復。
            var reloaded = new FavoritesStore(file);
            Assert.True(reloaded.Contains("/TestRoot/Sub"));

            reloaded.Toggle("/TestRoot/Sub"); // 外す
            Assert.False(reloaded.Contains("/TestRoot/Sub"));
        }

        [Fact]
        public async Task FavoritesSource_ResolvesReferences_AsVirtualFolder()
        {
            ContentDatabase reg = await ScannedAsync();
            var store = new FavoritesStore(Path.Combine(_root, "fav.json"));
            store.Add("/TestRoot/Sub");          // フォルダ参照
            store.Add("/TestRoot/a.txt");        // アセット参照
            store.Add("/TestRoot/tex.znasset");  // 実アセット参照
            var fav = new FavoritesContentSource(store, reg, reg);

            Assert.Contains(fav.Roots, r => r.Path == FavoritesContentSource.RootPath && r.Kind == ContentItemKind.VirtualFolder);

            var items = fav.GetItems(FavoritesContentSource.RootPath);
            Assert.Contains(items, i => i.Path == "/TestRoot/Sub" && i.Kind == ContentItemKind.Folder);
            Assert.Contains(items, i => i.Path == "/TestRoot/a.txt" && i.Kind == ContentItemKind.Asset);

            // お気に入り経由のアセットも通常(FileSystem)ソースと同じ型ID/AssetId を持つこと。
            // これが空だと ActivateItemAsync が型解決/ロードできず、ダブルクリックしても開かない(回帰防止)。
            var fs = new FileSystemContentSource(reg, reg, new ContentMount(_roots));
            ContentItem fsTex = Assert.Single(fs.GetItems("/TestRoot"), i => i.Path == "/TestRoot/tex.znasset");
            ContentItem favTex = Assert.Single(items, i => i.Path == "/TestRoot/tex.znasset");
            Assert.Equal(fsTex.TypeId, favTex.TypeId);
            Assert.Equal(fsTex.AssetId, favTex.AssetId);

            // ツリー用はフォルダのみ。
            var folders = fav.GetFolders(FavoritesContentSource.RootPath);
            Assert.Contains(folders, i => i.Path == "/TestRoot/Sub");
            Assert.DoesNotContain(folders, i => i.Kind == ContentItemKind.Asset);
        }

        [Fact]
        public async Task SourceRegistry_AggregatesRoots_AndRoutes()
        {
            ContentDatabase reg = await ScannedAsync();
            var store = new FavoritesStore(Path.Combine(_root, "fav.json"));
            store.Add("/TestRoot/Sub");

            var registry = new ContentSourceRegistry();
            registry.Add(new FileSystemContentSource(reg, reg, new ContentMount(_roots)));
            registry.Add(new FavoritesContentSource(store, reg, reg));

            // ルートは実ルート + Favorites。
            Assert.Contains(registry.Roots, r => r.Path == "/TestRoot");
            Assert.Contains(registry.Roots, r => r.Path == FavoritesContentSource.RootPath);

            // ルーティング: fav: は仮想、実パスは実。
            Assert.True(registry.IsVirtual(FavoritesContentSource.RootPath));
            Assert.False(registry.IsVirtual("/TestRoot"));
            Assert.Contains(registry.GetItems(FavoritesContentSource.RootPath), i => i.Path == "/TestRoot/Sub");
            Assert.Contains(registry.GetItems("/TestRoot"), i => i.Path == "/TestRoot/tex.znasset");
        }

        public void Dispose()
        {
            try { Directory.Delete(_root, recursive: true); } catch { }
        }
    }
}
