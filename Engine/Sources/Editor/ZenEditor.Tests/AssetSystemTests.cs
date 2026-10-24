using System;
using System.IO;
using System.Linq;
using Xunit;
using ZenEditor.Core;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;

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

        // フル decode 可能な最小 TGA(2x2・32bit truecolor)。TextureImporter は import で decode する。
        private string WriteTga(string relative)
        {
            string path = Path.Combine(_tmp, relative);
            Directory.CreateDirectory(Path.GetDirectoryName(path)!);
            var data = new byte[18 + 2 * 2 * 4];
            data[2] = 2;   // truecolor
            data[12] = 2;  // width = 2
            data[14] = 2;  // height = 2
            data[16] = 32; // depth
            File.WriteAllBytes(path, data);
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
        public void SourceRoot_Make_ProjectRelativeFirst_EvenOutsideProject()
        {
            string proj = Path.Combine(_tmp, "proj");
            string inProj = WriteFile("proj/Content/a.png");
            string sibling = WriteFile("RawAssets/b.png");
            string artRoot = Path.Combine(_tmp, "RawAssets");

            var roots = new SourceRootRegistry { ProjectRoot = proj };
            roots.SetRoot("Art", artRoot);

            // プロジェクト相対が最優先(登録ルート配下でも同一ドライブなら '..' で遡る相対)。
            Assert.Equal(SourceRootKind.Project, roots.Make(inProj).Kind);
            Assert.Equal("Content/a.png", roots.Make(inProj).Path);
            SourceRef outside = roots.Make(sibling);
            Assert.Equal(SourceRootKind.Project, outside.Kind);
            Assert.Equal("../RawAssets/b.png", outside.Path);
            Assert.True(roots.TryResolve(outside, out string abs));
            Assert.Equal(Path.GetFullPath(sibling), Path.GetFullPath(abs));

            // プロジェクト未ロードなら登録ルート → 絶対。
            var noProject = new SourceRootRegistry();
            noProject.SetRoot("Art", artRoot);
            Assert.Equal(SourceRootKind.NamedRoot, noProject.Make(sibling).Kind);
            Assert.Equal(SourceRootKind.Absolute, noProject.Make(inProj).Kind);
        }

        [Fact]
        public void SourceRef_Encode_Parse_RoundTrip_AndLegacyAbsolute()
        {
            Assert.Equal("../Raw/a.fbx", SourceRef.ProjectRelative("..\\Raw\\a.fbx").Encode());
            Assert.Equal("root://Art/chars/hero.fbx", SourceRef.Named("Art", "chars/hero.fbx").Encode());

            SourceRef named = SourceRef.Parse("root://Art/chars/hero.fbx")!;
            Assert.Equal(SourceRootKind.NamedRoot, named.Kind);
            Assert.Equal("Art", named.RootId);
            Assert.Equal("chars/hero.fbx", named.Path);

            Assert.Equal(SourceRootKind.Project, SourceRef.Parse("Content/a.png")!.Kind);
            Assert.Equal(SourceRootKind.Absolute, SourceRef.Parse(@"E:\Assets\a.png")!.Kind); // 旧記録
            Assert.Null(SourceRef.Parse(""));
            Assert.Null(SourceRef.Parse("root://NoSlash"));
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

        // ===== AssetImporterRegistry =====

        [Fact]
        public void ImporterRegistry_ResolveImporter_IsLastWins()
        {
            var reg = new AssetImporterRegistry();
            var first = new FakeImporter(".png");
            var second = new FakeImporter(".png");
            reg.RegisterImporter(first);
            reg.RegisterImporter(second);

            Assert.Same(second, reg.FindImporter("foo.png")); // 後勝ち
        }

        [Fact]
        public void ImporterRegistry_ResolveImporter_HigherPriorityWins()
        {
            var reg = new AssetImporterRegistry();
            var low = new FakeImporter(".png", priority: 0);
            var high = new FakeImporter(".png", priority: 10);
            reg.RegisterImporter(high); // 先に登録した高優先が
            reg.RegisterImporter(low);  // 後の低優先より勝つ(登録順より Priority)

            Assert.Same(high, reg.FindImporter("a.png"));
        }

        [Fact]
        public void ImporterRegistry_ResolveImporter_NoMatch_Fails()
        {
            var reg = new AssetImporterRegistry();
            reg.RegisterImporter(new FakeImporter(".png"));
            Assert.Null(reg.FindImporter("foo.fbx"));
        }

        // ===== AssetTypeRegistry =====

        [Fact]
        public void Registry_Creators_ListsCreatableTypes()
        {
            var reg = new AssetTypeRegistry();
            reg.RegisterType(new AssetTypeDescriptor { Type = typeof(LevelAsset), DisplayName = "Level", Factory = new LevelFactory() });
            reg.RegisterType(new AssetTypeDescriptor { Type = typeof(Texture2DAsset), DisplayName = "Texture" });

            Assert.Single(reg.CreatableTypes);
            Assert.Equal("Level", reg.CreatableTypes.First().DisplayName);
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
            string file = WriteTga("tex.tga");
            var svc = MakeService(out SourceRootRegistry roots);
            roots.SetRoot("Art", _tmp);

            AssetImportOutcome outcome = svc.Import(file);

            Assert.True(outcome.Success);
            Assert.Single(outcome.Result.Assets);
            AssetImportRecord rec = outcome.Record!;
            Assert.Equal(SourceRootKind.NamedRoot, rec.Source.Kind);     // _tmp を Art ルートにマップ済み
            Assert.Equal("tex.tga", rec.Source.FileName);
            Assert.False(string.IsNullOrEmpty(rec.SourceHash));
            Assert.Equal(new FileInfo(file).Length, rec.SourceSize);
        }

        [Fact]
        public void ImportResult_CanReturnWarnings()
        {
            AssetImportResult result = AssetImportResult.Ok(
                new Asset[] { new LevelAsset() },
                new[] { "fallback material was assigned" });

            Assert.True(result.Success);
            Assert.Equal("fallback material was assigned", Assert.Single(result.Warnings));
        }

        [Fact]
        public void Reimport_ResolvesViaRoots()
        {
            string file = WriteTga("re.tga");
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
                SourceSize = 10,
                SourceModifiedUtc = DateTime.UtcNow,
            };
            Assert.True(rec.IsSourceOutOfDate(11, rec.SourceModifiedUtc));
            Assert.False(rec.IsSourceOutOfDate(10, rec.SourceModifiedUtc));
        }

        // ===== パストラバーサル検証(PathHelper.IsUnderContentRoot) =====

        [Fact]
        public void IsUnderContentRoot_AllowsPathsInside()
        {
            string root = Path.Combine(_tmp, "Content");
            Assert.True(PathHelper.IsUnderContentRoot(root, Path.Combine(root, "Sub", "a.png")));
            Assert.True(PathHelper.IsUnderContentRoot(root, root)); // ルート自身
        }

        [Fact]
        public void IsUnderContentRoot_RejectsTraversalEscape()
        {
            string root = Path.Combine(_tmp, "Content");
            // ".." でルート外(_tmp/Secret)へ脱出 → 拒否
            Assert.False(PathHelper.IsUnderContentRoot(root, Path.Combine(root, "..", "Secret", "a.png")));
        }

        [Fact]
        public void IsUnderContentRoot_RejectsSiblingPrefixBoundary()
        {
            string root = Path.Combine(_tmp, "Content");
            // "ContentEvil" は "Content" 配下ではない(境界の取り違え防止)
            Assert.False(PathHelper.IsUnderContentRoot(root, Path.Combine(_tmp, "ContentEvil", "x")));
        }

        private AssetImportService MakeService(out SourceRootRegistry roots)
        {
            var reg = new AssetImporterRegistry();
            reg.RegisterImporter(new TextureImporter());
            roots = new SourceRootRegistry();
            // Import/Reimport(in-memory)テストでは DB を使わないので空のレジストリ/マウントで十分。
            var mount = new ContentMount(new List<PathPair>());
            var db = new ContentDatabase(mount, new ManagedDirectoryEnumerator(), sync: null);
            var types = new AssetTypeRegistry();
            var serializer = new AssetSerializer(types);
            var manager = new AssetManager(serializer, db, mount, db, new AssetSessionRegistry());
            return new AssetImportService(reg, roots, db, mount, serializer, manager);
        }

        private sealed class FakeImporter : AbstractAssetImporter
        {
            public override int Priority { get; }
            protected override IReadOnlyList<string> SupportedExtensions { get; }
            public FakeImporter(string ext, int priority = 0) { SupportedExtensions = [ext]; Priority = priority; }
            public override AssetImportResult Import(AssetImportContext context) =>
                AssetImportResult.Ok(new LevelAsset());
        }
    }
}
