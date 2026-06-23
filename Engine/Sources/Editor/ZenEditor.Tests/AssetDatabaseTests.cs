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
    /// AssetRegistry(高速・非同期・増分)の索引構築と列挙/検索/増分。Win32 は使わず Managed 列挙で決定的に。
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

        private async Task<AssetRegistry> CreateScannedAsync()
        {
            var roots = new List<PathPair> { new() { RootPath = "/TestRoot", ContentPath = _root } };
            var reg = new AssetRegistry(roots, new ManagedDirectoryEnumerator(), sync: null);
            await reg.ScanAsync();
            return reg;
        }

        [Fact]
        public async Task Scan_RegistersContentRoot_UnderVirtualRoot()
        {
            AssetRegistry reg = await CreateScannedAsync();
            Assert.Contains("/TestRoot", reg.EnumerateSubPaths("/").ToList());
        }

        [Fact]
        public async Task EnumerateSubPaths_ReturnsImmediateChildFolders()
        {
            AssetRegistry reg = await CreateScannedAsync();
            Assert.Contains("/TestRoot/Sub", reg.EnumerateSubPaths("/TestRoot").ToList());
        }

        [Fact]
        public async Task EnumerateFiles_ReturnsImmediateChildFiles_NotNested()
        {
            AssetRegistry reg = await CreateScannedAsync();
            var files = reg.EnumerateFiles("/TestRoot").ToList();
            Assert.Contains("/TestRoot/a.txt", files);
            Assert.DoesNotContain("/TestRoot/Sub/b.txt", files);
        }

        [Fact]
        public async Task EnumerateSubPaths_Recursive_IncludesNested()
        {
            AssetRegistry reg = await CreateScannedAsync();
            var all = reg.EnumerateSubPaths("/", SearchOption.AllDirectories).ToList();
            Assert.Contains("/TestRoot", all);
            Assert.Contains("/TestRoot/Sub", all);
        }

        [Fact]
        public async Task Search_FindsByNameSubstring_ScopedAndRecursive()
        {
            AssetRegistry reg = await CreateScannedAsync();
            var hits = reg.Search("b.txt", "/TestRoot").ToList();
            Assert.Contains("/TestRoot/Sub/b.txt", hits);
            Assert.DoesNotContain("/TestRoot/a.txt", hits);
        }

        [Fact]
        public async Task TryGetAssetPath_ByAssetId_ReturnsVirtualPath()
        {
            var assetId = AssetId.New();
            AssetFile.Save(
                Path.Combine(_root, "Asset.znasset"),
                new AssetFileHeader { AssetId = assetId },
                ReadOnlySpan<byte>.Empty);

            AssetRegistry reg = await CreateScannedAsync();

            Assert.True(reg.TryGetAssetPath(assetId, out string path));
            Assert.Equal("/TestRoot/Asset.znasset", path);
        }

        [Fact]
        public async Task ApplyRemoved_RemovesSubtree_FromExternalDelete()
        {
            // ContentPath はバックスラッシュ(実構成と同じ)。実→仮想変換が区切り/大小を吸収すること。
            AssetRegistry reg = await CreateScannedAsync();
            Assert.Contains("/TestRoot/Sub", reg.EnumerateSubPaths("/TestRoot").ToList());

            int loaded = 0;
            reg.OnFileLoaded += () => loaded++;
            reg.ApplyRemoved(Path.Combine(_root, "Sub")); // エクスプローラ削除相当

            Assert.DoesNotContain("/TestRoot/Sub", reg.EnumerateSubPaths("/TestRoot").ToList());
            Assert.False(reg.FolderExists("/TestRoot/Sub"));
            Assert.Equal(1, loaded);
        }

        [Fact]
        public async Task ApplyCreated_AddsNode_FromExternalCreate()
        {
            AssetRegistry reg = await CreateScannedAsync();
            string newReal = Path.Combine(_root, "Added");
            Directory.CreateDirectory(newReal);

            reg.ApplyCreated(newReal);

            Assert.Contains("/TestRoot/Added", reg.EnumerateSubPaths("/TestRoot").ToList());
        }

        [Fact]
        public async Task ScanAsync_FiresOnFileLoadedOnce()
        {
            var roots = new List<PathPair> { new() { RootPath = "/TestRoot", ContentPath = _root } };
            var reg = new AssetRegistry(roots, new ManagedDirectoryEnumerator(), sync: null);
            int loaded = 0;
            reg.OnFileLoaded += () => loaded++;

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
