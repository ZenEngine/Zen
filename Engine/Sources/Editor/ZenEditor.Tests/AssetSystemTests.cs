using System;
using System.IO;
using System.Linq;
using Xunit;
using ZenEditor.Core;
using ZenEditor.Core.Assets;

namespace ZenEditor.Tests
{
    public class AssetSystemTests : IDisposable
    {
        private readonly string _tmp;

        public AssetSystemTests()
        {
            _tmp = Path.Combine(Path.GetTempPath(), "zen-asset-tests-" + Guid.NewGuid().ToString("N"));
            Directory.CreateDirectory(_tmp);
        }

        public void Dispose()
        {
            try { Directory.Delete(_tmp, recursive: true); } catch { /* best effort */ }
        }

        private string WriteFile(string relative, string content = "data")
        {
            string path = Path.Combine(_tmp, relative);
            Directory.CreateDirectory(Path.GetDirectoryName(path)!);
            File.WriteAllText(path, content);
            return path;
        }

        // ===== SourceRootRegistry =====

        [Fact]
        public void SourceRoot_Make_PrefersNamedRoot()
        {
            string artRoot = Path.Combine(_tmp, "art");
            string file = WriteFile("art/chars/hero.fbx");
            var roots = new SourceRootRegistry();
            roots.SetRoot("ArtDepot", artRoot);

            SourceRef src = roots.Make(file);

            Assert.Equal(SourceRootKind.NamedRoot, src.Kind);
            Assert.Equal("ArtDepot", src.RootId);
            Assert.Equal("chars/hero.fbx", src.Path);
            Assert.Equal("hero.fbx", src.FileName);
        }

        [Fact]
        public void SourceRoot_Make_FallsBackToProjectThenAbsolute()
        {
            string proj = Path.Combine(_tmp, "proj");
            string inProj = WriteFile("proj/Content/a.png");
            string scratch = WriteFile("elsewhere/b.png");

            var roots = new SourceRootRegistry { ProjectRoot = proj };

            Assert.Equal(SourceRootKind.Project, roots.Make(inProj).Kind);
            Assert.Equal("Content/a.png", roots.Make(inProj).Path);
            Assert.Equal(SourceRootKind.Absolute, roots.Make(scratch).Kind);
        }

        [Fact]
        public void SourceRoot_Resolve_RoundTripsNamedRoot()
        {
            string artRoot = Path.Combine(_tmp, "art");
            string file = WriteFile("art/x/y.fbx");
            var roots = new SourceRootRegistry();
            roots.SetRoot("Art", artRoot);

            SourceRef src = roots.Make(file);
            Assert.True(roots.TryResolve(src, out string abs));
            Assert.Equal(Path.GetFullPath(file), Path.GetFullPath(abs));
        }

        [Fact]
        public void SourceRoot_Resolve_UnmappedRoot_Fails()
        {
            var roots = new SourceRootRegistry();
            SourceRef src = SourceRef.Named("Missing", "a/b.fbx");
            Assert.False(roots.TryResolve(src, out _));
        }

        // ===== AssetTypeRegistry =====

        [Fact]
        public void Registry_ResolveImporter_IsLastWins()
        {
            var reg = new AssetTypeRegistry();
            var first = new FakeImporter("First", ".png");
            var second = new FakeImporter("Second", ".png");
            reg.RegisterImporter(first);
            reg.RegisterImporter(second);

            Assert.True(reg.TryResolveImporter("foo.png", out IAssetImporter winner));
            Assert.Same(second, winner); // 後勝ち
        }

        [Fact]
        public void Registry_ResolveImporter_NoMatch_Fails()
        {
            var reg = new AssetTypeRegistry();
            reg.RegisterImporter(new FakeImporter("Png", ".png"));
            Assert.False(reg.TryResolveImporter("foo.fbx", out _));
        }

        [Fact]
        public void Registry_Creators_ListsCreatableTypes()
        {
            var reg = new AssetTypeRegistry();
            reg.RegisterType(new AssetTypeDescriptor { Type = new("World"), DisplayName = "World", Creator = new WorldCreator() });
            reg.RegisterType(new AssetTypeDescriptor { Type = new("Texture2D"), DisplayName = "Texture" });

            Assert.Single(reg.Creators);
            Assert.Equal("World", reg.Creators.First().DisplayName);
        }

        // ===== AssetImportService =====

        [Fact]
        public void Import_UnknownExtension_Fails()
        {
            string file = WriteFile("a.unknown");
            var svc = MakeService(out _);
            AssetImportOutcome outcome = svc.Import(file);
            Assert.False(outcome.Success);
        }

        [Fact]
        public void Import_ProducesResultAndRecord()
        {
            string file = WriteFile("tex.png", "pngbytes");
            var svc = MakeService(out SourceRootRegistry roots);
            roots.SetRoot("Art", _tmp);

            AssetImportOutcome outcome = svc.Import(file);

            Assert.True(outcome.Success);
            Assert.Single(outcome.Result.Assets);
            AssetImportRecord rec = outcome.Record!;
            Assert.Equal("Texture (PNG)", rec.ImporterName);
            Assert.Equal(SourceRootKind.NamedRoot, rec.Source.Kind);     // _tmp を Art ルートにマップ済み
            Assert.Equal("tex.png", rec.Source.FileName);
            Assert.False(string.IsNullOrEmpty(rec.SourceHash));
            Assert.Equal(new FileInfo(file).Length, rec.SourceSize);
        }

        [Fact]
        public void Reimport_ResolvesViaRoots()
        {
            string file = WriteFile("re.png", "x");
            var svc = MakeService(out SourceRootRegistry roots);
            roots.SetRoot("Art", _tmp);

            AssetImportRecord rec = svc.Import(file).Record!;
            AssetImportOutcome again = svc.Reimport(rec);

            Assert.True(again.Success);
        }

        [Fact]
        public void Record_IsSourceOutOfDate_DetectsSizeChange()
        {
            var rec = new AssetImportRecord
            {
                Source = SourceRef.Absolute("x"),
                ImporterName = "i",
                SourceSize = 10,
                SourceModifiedUtc = DateTime.UtcNow,
            };
            Assert.True(rec.IsSourceOutOfDate(11, rec.SourceModifiedUtc));
            Assert.False(rec.IsSourceOutOfDate(10, rec.SourceModifiedUtc));
        }

        // ===== パストラバーサル検証(AssetPathHelper.IsUnderContentRoot) =====

        [Fact]
        public void IsUnderContentRoot_AllowsPathsInside()
        {
            string root = Path.Combine(_tmp, "Content");
            Assert.True(AssetPathHelper.IsUnderContentRoot(root, Path.Combine(root, "Sub", "a.png")));
            Assert.True(AssetPathHelper.IsUnderContentRoot(root, root)); // ルート自身
        }

        [Fact]
        public void IsUnderContentRoot_RejectsTraversalEscape()
        {
            string root = Path.Combine(_tmp, "Content");
            // ".." でルート外(_tmp/Secret)へ脱出 → 拒否
            Assert.False(AssetPathHelper.IsUnderContentRoot(root, Path.Combine(root, "..", "Secret", "a.png")));
        }

        [Fact]
        public void IsUnderContentRoot_RejectsSiblingPrefixBoundary()
        {
            string root = Path.Combine(_tmp, "Content");
            // "ContentEvil" は "Content" 配下ではない(境界の取り違え防止)
            Assert.False(AssetPathHelper.IsUnderContentRoot(root, Path.Combine(_tmp, "ContentEvil", "x")));
        }

        private AssetImportService MakeService(out SourceRootRegistry roots)
        {
            var reg = new AssetTypeRegistry();
            reg.RegisterImporter(new TextureImporter());
            roots = new SourceRootRegistry();
            return new AssetImportService(reg, roots);
        }

        private sealed class FakeImporter : AbstractAssetImporter
        {
            public override string Name { get; }
            protected override IReadOnlyList<string> SupportedExtensions { get; }
            public FakeImporter(string name, string ext) { Name = name; SupportedExtensions = [ext]; }
            public override AssetImportResult Import(AssetImportContext context) =>
                AssetImportResult.Ok(new WorldAsset());
        }
    }
}
