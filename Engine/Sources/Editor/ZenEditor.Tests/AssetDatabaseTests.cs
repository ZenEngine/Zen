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
    /// <summary>
    /// ContentDatabase(高速・非同期・増分)の索引構築と列挙/検索/増分。Win32 は使わず Managed 列挙で決定的に。
    /// </summary>
    public class AssetDatabaseTests : IDisposable
    {
        private readonly string _root;

        public AssetDatabaseTests()
        {
            _root = Path.Combine(Path.GetTempPath(), "ZenEditorTests_" + Guid.NewGuid().ToString("N"));
            Directory.CreateDirectory(Path.Combine(_root, "Sub"));
            File.WriteAllText(Path.Combine(_root, "a.txt"), "x");
            File.WriteAllText(Path.Combine(_root, "Sub", "b.txt"), "y");
        }

        private async Task<ContentDatabase> CreateScannedAsync()
        {
            var roots = new List<PathPair> { new() { RootPath = "/TestRoot", ContentPath = _root } };
            var reg = new ContentDatabase(new ContentMount(roots), new ManagedDirectoryEnumerator(), sync: null);
            await reg.ScanAsync();
            return reg;
        }

        [Fact]
        public async Task Scan_RegistersContentRoot_UnderVirtualRoot()
        {
            ContentDatabase reg = await CreateScannedAsync();
            Assert.Contains("/TestRoot", reg.EnumerateSubPaths("/").ToList());
        }

        [Fact]
        public async Task EnumerateSubPaths_ReturnsImmediateChildFolders()
        {
            ContentDatabase reg = await CreateScannedAsync();
            Assert.Contains("/TestRoot/Sub", reg.EnumerateSubPaths("/TestRoot").ToList());
        }

        [Fact]
        public async Task EnumerateFiles_ReturnsImmediateChildFiles_NotNested()
        {
            ContentDatabase reg = await CreateScannedAsync();
            var files = reg.EnumerateFiles("/TestRoot").ToList();
            Assert.Contains("/TestRoot/a.txt", files);
            Assert.DoesNotContain("/TestRoot/Sub/b.txt", files);
        }

        [Fact]
        public async Task EnumerateSubPaths_Recursive_IncludesNested()
        {
            ContentDatabase reg = await CreateScannedAsync();
            var all = reg.EnumerateSubPaths("/", SearchOption.AllDirectories).ToList();
            Assert.Contains("/TestRoot", all);
            Assert.Contains("/TestRoot/Sub", all);
        }

        [Fact]
        public async Task Search_FindsByNameSubstring_ScopedAndRecursive()
        {
            ContentDatabase reg = await CreateScannedAsync();
            var hits = reg.Search("b.txt", "/TestRoot").ToList();
            Assert.Contains("/TestRoot/Sub/b.txt", hits);
            Assert.DoesNotContain("/TestRoot/a.txt", hits);
        }

        [Fact]
        public async Task TryGetAsset_RoundTripsByPathAndId_ForAssetFile()
        {
            AssetId id = AssetId.New();
            var header = new AssetFileHeader { AssetId = id, AssetTypeId = new AssetTypeId(7), SchemaVersion = 1 };
            AssetFile.Save(Path.Combine(_root, "scene.znasset"), header, ReadOnlySpan<byte>.Empty);

            ContentDatabase reg = await CreateScannedAsync();

            // path → record と id → record が往復し、メタ(id+型ID)が揃う。
            Assert.True(reg.TryGetAsset("/TestRoot/scene.znasset", out AssetRecord byPath));
            Assert.Equal(id, byPath.AssetId);
            Assert.Equal(new AssetTypeId(7), byPath.TypeId);

            Assert.True(reg.TryGetAsset(id, out AssetRecord byId));
            Assert.Equal("/TestRoot/scene.znasset", byId.Path);
            Assert.Equal(id, byId.AssetId);

            // フォルダ(id なし)・未知パスは false。
            Assert.False(reg.TryGetAsset("/TestRoot/Sub", out _));
            Assert.False(reg.TryGetAsset("/TestRoot/missing.znasset", out _));
        }

        [Fact]
        public async Task Enumerate_ReturnsAssetRecords_ExcludingFoldersNonAssetsAndRemoved()
        {
            AssetId id = AssetId.New();
            AssetFile.Save(Path.Combine(_root, "tex.znasset"),
                new AssetFileHeader { AssetId = id, AssetTypeId = new AssetTypeId(3), SchemaVersion = 1 }, ReadOnlySpan<byte>.Empty);
            ContentDatabase reg = await CreateScannedAsync();

            var all = reg.Enumerate().ToList();
            Assert.Contains(all, r => r.AssetId == id && r.Path == "/TestRoot/tex.znasset" && r.TypeId == new AssetTypeId(3));
            // フォルダや AssetId を持たないファイル(.txt)は含まれない。
            Assert.DoesNotContain(all, r => r.Path is "/TestRoot" or "/TestRoot/Sub");
            Assert.DoesNotContain(all, r => r.Path.EndsWith("a.txt", StringComparison.Ordinal));

            // 外部削除後は列挙から外れる(RemoveSubtree は Nodes スロットを残すが IdByPath 経由で除外)。
            reg.ApplyRemoved(Path.Combine(_root, "tex.znasset"));
            Assert.DoesNotContain(reg.Enumerate().ToList(), r => r.AssetId == id);
        }

        [Fact]
        public async Task ApplyRemoved_RemovesSubtree_FromExternalDelete()
        {
            // ContentPath はバックスラッシュ(実構成と同じ)。実→仮想変換が区切り/大小を吸収すること。
            ContentDatabase reg = await CreateScannedAsync();
            Assert.Contains("/TestRoot/Sub", reg.EnumerateSubPaths("/TestRoot").ToList());

            int loaded = 0;
            reg.OnFileLoaded += _ => loaded++;
            reg.ApplyRemoved(Path.Combine(_root, "Sub")); // エクスプローラ削除相当

            Assert.DoesNotContain("/TestRoot/Sub", reg.EnumerateSubPaths("/TestRoot").ToList());
            Assert.False(reg.FolderExists("/TestRoot/Sub"));
            Assert.Equal(1, loaded);
        }

        [Fact]
        public async Task ApplyCreated_AddsNode_FromExternalCreate()
        {
            ContentDatabase reg = await CreateScannedAsync();
            string newReal = Path.Combine(_root, "Added");
            Directory.CreateDirectory(newReal);

            reg.ApplyCreated(newReal);

            Assert.Contains("/TestRoot/Added", reg.EnumerateSubPaths("/TestRoot").ToList());
        }

        /// <summary>
        /// 通知が届いた時点でもう消えているファイル(作成 → 即削除・消えたフォルダの中)でも例外を出さない。
        /// 以前はヘッダ読みの DirectoryNotFoundException が Watcher のスレッドで未処理になり、プロセスごと落ちた。
        /// </summary>
        [Fact]
        public async Task ApplyCreated_VanishedFile_DoesNotThrow()
        {
            ContentDatabase reg = await CreateScannedAsync();

            reg.ApplyCreated(Path.Combine(_root, "Gone", "clip.znasset")); // 親フォルダごと無い
            reg.ApplyCreated(Path.Combine(_root, "gone.znasset"));         // ファイルが無い
            reg.ApplyRemoved(Path.Combine(_root, "Gone"));                 // 続く削除通知で外れる
            reg.ApplyRemoved(Path.Combine(_root, "gone.znasset"));

            Assert.DoesNotContain("/TestRoot/Gone", reg.EnumerateSubPaths("/TestRoot").ToList());
        }

        [Fact]
        public async Task ScanAsync_FiresOnFileLoadedOnce()
        {
            var roots = new List<PathPair> { new() { RootPath = "/TestRoot", ContentPath = _root } };
            var reg = new ContentDatabase(new ContentMount(roots), new ManagedDirectoryEnumerator(), sync: null);
            int loaded = 0;
            reg.OnFileLoaded += _ => loaded++;

            await reg.ScanAsync();
            await reg.ScanAsync(); // 2 回目は何もしない

            Assert.Equal(1, loaded);
        }

        public void Dispose()
        {
            try { Directory.Delete(_root, recursive: true); } catch { }
        }
    }
}
