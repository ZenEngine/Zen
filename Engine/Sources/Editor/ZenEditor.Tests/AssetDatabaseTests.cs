using System.Collections.Generic;
using System.IO;
using System.Linq;
using Xunit;
using ZenEditor.Core;
using ZenEditor.Core.Assets;

namespace ZenEditor.Tests
{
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

        private AssetDatabase CreateScanned()
        {
            var roots = new List<PathPair>
            {
                new PathPair { RootPath = "/TestRoot", ContentPath = _root },
            };
            var db = new AssetDatabase(roots);
            db.Tick(); // 初回スキャン
            return db;
        }

        [Fact]
        public void Scan_RegistersContentRoot_UnderVirtualRoot()
        {
            var db = CreateScanned();
            var top = db.EnumerateSubPaths("/").ToList();
            Assert.Contains("/TestRoot", top);
        }

        [Fact]
        public void EnumerateSubPaths_ReturnsImmediateChildFolders()
        {
            var db = CreateScanned();
            var children = db.EnumerateSubPaths("/TestRoot").ToList();
            Assert.Contains("/TestRoot/Sub", children);
        }

        [Fact]
        public void EnumerateFiles_ReturnsImmediateChildFiles()
        {
            var db = CreateScanned();
            var files = db.EnumerateFiles("/TestRoot").ToList();
            Assert.Contains("/TestRoot/a.txt", files);
            Assert.DoesNotContain("/TestRoot/Sub/b.txt", files); // 直下のみ
        }

        [Fact]
        public void EnumerateSubPaths_Recursive_IncludesNested()
        {
            var db = CreateScanned();
            var all = db.EnumerateSubPaths("/", SearchOption.AllDirectories).ToList();
            Assert.Contains("/TestRoot", all);
            Assert.Contains("/TestRoot/Sub", all);
        }

        [Fact]
        public void Tick_FiresOnFileLoadedOnce()
        {
            var roots = new List<PathPair> { new PathPair { RootPath = "/TestRoot", ContentPath = _root } };
            var db = new AssetDatabase(roots);
            int loaded = 0;
            db.OnFileLoaded += () => loaded++;

            db.Tick();
            db.Tick(); // 2 回目は何もしない

            Assert.Equal(1, loaded);
        }

        public void Dispose()
        {
            try { Directory.Delete(_root, recursive: true); } catch { }
        }
    }
}
