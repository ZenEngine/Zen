using System;
using System.Collections.Generic;
using System.IO;
using Xunit;
using ZenEditor.Core.Assets;

namespace ZenEditor.Tests
{
    /// <summary>
    /// AssetSystemV2 §6 実装順 2: 依存の三状態(Present/Missing/Unknown)・機械横断の鍵・BuildKey 符号化の単体検証。
    /// resolver を通す統合シナリオは AssetPathResolverTests 側。
    /// </summary>
    public class CookDependencyTests : IDisposable
    {
        private readonly string _root;

        public CookDependencyTests()
        {
            _root = Path.Combine(Path.GetTempPath(), "zen-cookdep-" + Guid.NewGuid().ToString("N"));
            Directory.CreateDirectory(_root);
        }

        public void Dispose()
        {
            try { Directory.Delete(_root, recursive: true); } catch (IOException) { }
        }

        private sealed class MapMount : IContentMount
        {
            public readonly List<PathPair> RootList = new();
            public IReadOnlyList<PathPair> Roots => RootList;
            public bool TryResolve(string virtualPath, out string filePath)
            {
                foreach (PathPair root in RootList)
                {
                    if (virtualPath.StartsWith(root.RootPath + "/", StringComparison.Ordinal))
                    {
                        filePath = Path.Combine(root.ContentPath, virtualPath.Substring(root.RootPath.Length + 1));
                        return true;
                    }
                }
                filePath = string.Empty;
                return false;
            }
        }

        [Fact]
        public void Observe_DistinguishesPresentMissingUnknown()
        {
            string file = Path.Combine(_root, "a.bin");
            File.WriteAllText(file, "abc");
            Assert.Equal(CookDependencyObservation.Present, CookDependencyLocator.Observe(file, out string hash));
            Assert.Equal(AssetHash.OfFileHex(file), hash);

            Assert.Equal(CookDependencyObservation.Missing, CookDependencyLocator.Observe(Path.Combine(_root, "none.bin"), out _));
            Assert.Equal(CookDependencyObservation.Missing, CookDependencyLocator.Observe(Path.Combine(_root, "no-dir", "x.bin"), out _));
            Assert.Equal(CookDependencyObservation.Missing, CookDependencyLocator.Observe(null, out _));

            // 同名ディレクトリ = 開けるが読めない(アクセス拒否)。不在ではなく観測失敗。
            string dir = Path.Combine(_root, "denied.bin");
            Directory.CreateDirectory(dir);
            Assert.Equal(CookDependencyObservation.Unknown, CookDependencyLocator.Observe(dir, out _));
        }

        [Fact]
        public void PortableKey_PrefersMountThenProjectThenEngine_AndRoundTrips()
        {
            string engine = Path.Combine(_root, "Engine");
            string project = Path.Combine(_root, "Proj");
            string content = Path.Combine(project, "Assets");
            Directory.CreateDirectory(Path.Combine(content, "Mat"));
            Directory.CreateDirectory(Path.Combine(engine, "Shaders"));
            var mount = new MapMount();
            mount.RootList.Add(new PathPair { RootPath = "/Game", ContentPath = content });
            var locator = new CookDependencyLocator(mount, null, engine, project);

            string inMount = Path.Combine(content, "Mat", "m.znasset");
            string inProject = Path.Combine(project, "Config", "x.toml");
            string inEngine = Path.Combine(engine, "Shaders", "s.slang");
            string outside = Path.Combine(_root, "elsewhere.bin");

            Assert.Equal("/Game/Mat/m.znasset", locator.ToPortableKey(inMount));
            Assert.Equal("project:/Config/x.toml", locator.ToPortableKey(inProject));
            Assert.Equal("engine:/Shaders/s.slang", locator.ToPortableKey(inEngine));
            Assert.StartsWith("abs:", locator.ToPortableKey(outside));

            foreach (string path in new[] { inMount, inProject, inEngine, outside })
            {
                Assert.Equal(Path.GetFullPath(path), locator.ToAbsolutePath(locator.ToPortableKey(path)));
            }
        }

        [Fact]
        public void PortableKey_IsIdenticalAcrossRelocatedWorkspaces()
        {
            string a = Path.Combine(_root, "WsA");
            string b = Path.Combine(_root, "WsB");
            var locA = new CookDependencyLocator(null, null, a, a);
            var locB = new CookDependencyLocator(null, null, b, b);
            Assert.Equal(
                locA.ToPortableKey(Path.Combine(a, "Sub", "dep.bin")),
                locB.ToPortableKey(Path.Combine(b, "Sub", "dep.bin")));
            Assert.Null(CookDependencyLocator.Unrooted.ToAbsolutePath("project:/x")); // ルート未構成では解決不能(= Unknown 側)
        }

        [Fact]
        public void BuildKey_EncodesKindAndState_OrderIndependent_NoAbsolutePath()
        {
            static CookManifest.CookDependencyEntry E(CookDependencyKind kind, string key, CookDependencyState state, string hash) =>
                new() { Kind = kind, Key = key, State = state, Hash = hash, Path = @"C:\machine\specific\path" };

            var present = E(CookDependencyKind.Path, "project:/a.inc", CookDependencyState.Present, "AB");
            var missing = E(CookDependencyKind.Path, "project:/a.inc", CookDependencyState.Missing, string.Empty);
            var asset = E(CookDependencyKind.Asset, "project:/a.inc", CookDependencyState.Present, "AB");
            var other = E(CookDependencyKind.Path, "project:/b.inc", CookDependencyState.Present, "CD");

            string k1 = CookManifest.ComputeBuildKey("s", new[] { present, other });
            Assert.Equal(k1, CookManifest.ComputeBuildKey("s", new[] { other, present })); // 順序非依存
            Assert.NotEqual(k1, CookManifest.ComputeBuildKey("s", new[] { missing, other })); // 状態が鍵に入る
            Assert.NotEqual(k1, CookManifest.ComputeBuildKey("s", new[] { asset, other })); // 種類が鍵に入る
            Assert.NotEqual(CookManifest.ComputeBuildKey("s", Array.Empty<CookManifest.CookDependencyEntry>()),
                CookManifest.ComputeBuildKey("s", new[] { missing })); // 「不在を記録した」と「依存なし」は別ビルド
            // 診断用の絶対パス(Path)は鍵に影響しない
            var relocated = E(CookDependencyKind.Path, "project:/a.inc", CookDependencyState.Present, "AB");
            relocated.Path = @"D:\other\machine";
            Assert.Equal(k1, CookManifest.ComputeBuildKey("s", new[] { relocated, other }));
        }

        [Fact]
        public void DependenciesStillMatch_UnknownIsNotMissing_AndMissingRecordDetectsAppearance()
        {
            var locator = new CookDependencyLocator(null, null, _root, _root);
            string file = Path.Combine(_root, "dep.bin");
            var missingRecord = new List<CookManifest.CookDependencyEntry>
            {
                new() { Kind = CookDependencyKind.Path, Key = "project:/dep.bin", State = CookDependencyState.Missing },
            };
            Assert.True(CookManifest.DependenciesStillMatch(missingRecord, locator));  // 不在のまま
            File.WriteAllText(file, "v1");
            Assert.False(CookManifest.DependenciesStillMatch(missingRecord, locator)); // 現れた

            var presentRecord = new List<CookManifest.CookDependencyEntry>
            {
                new() { Kind = CookDependencyKind.Path, Key = "project:/dep.bin", State = CookDependencyState.Present, Hash = AssetHash.OfFileHex(file) },
            };
            Assert.True(CookManifest.DependenciesStillMatch(presentRecord, locator));
            Assert.True(CookManifest.TryComputeCurrentBuildKey("s", presentRecord, locator, out _));

            File.Delete(file);
            Directory.CreateDirectory(file); // 観測不能
            Assert.False(CookManifest.DependenciesStillMatch(presentRecord, locator));
            Assert.False(CookManifest.DependenciesStillMatch(missingRecord, locator)); // Unknown は Missing 一致にもならない
            Assert.False(CookManifest.TryComputeCurrentBuildKey("s", presentRecord, locator, out _)); // 候補鍵も作らない

            Directory.Delete(file);
            Assert.True(CookManifest.DependenciesStillMatch(missingRecord, locator)); // 解消後は再評価できる
        }

        [Fact]
        public void OldManifestFormat_IsTreatedAsStale()
        {
            string path = Path.Combine(_root, "x.znasset" + CookManifest.Extension);
            File.WriteAllText(path, "{\"Version\":1,\"StaticKey\":\"s\",\"Dependencies\":[{\"Path\":\"C:/x\",\"Hash\":\"AB\"}],\"ProductHash\":\"\",\"Warnings\":[]}");
            Assert.Null(CookManifest.TryLoad(path));
        }

        [Fact]
        public void Context_RecordsMissingAndPresent_ButNotUnknown()
        {
            var locator = new CookDependencyLocator(null, null, _root, _root);
            var context = new AssetCookContext
            {
                AssetFilePath = Path.Combine(_root, "src.znasset"),
                OutputPath = Path.Combine(_root, "out.znasset"),
                Locator = locator,
                DependencyPathResolver = id => id == new AssetId(1, 2) ? Path.Combine(_root, "asset.znasset") : null,
            };
            Assert.False(context.TryOpenSource(Path.Combine(_root, "opt.inc"), out _));
            Assert.Null(context.OpenDependencySource(new AssetId(1, 2)));   // 解決先ファイル無し
            Assert.Null(context.OpenDependencySource(new AssetId(3, 4)));   // 未登録
            Assert.Throws<FileNotFoundException>(() => context.OpenSource(Path.Combine(_root, "req.inc")));
            Assert.Collection(context.SourceDependencies,
                d => { Assert.Equal(CookDependencyKind.Path, d.Kind); Assert.Equal("project:/opt.inc", d.Key); Assert.Equal(CookDependencyState.Missing, d.State); },
                d => { Assert.Equal(CookDependencyKind.Asset, d.Kind); Assert.Equal(new AssetId(1, 2).ToString(), d.Key); Assert.Equal(CookDependencyState.Missing, d.State); },
                d => { Assert.Equal(CookDependencyKind.Asset, d.Kind); Assert.Equal(new AssetId(3, 4).ToString(), d.Key); Assert.Equal(CookDependencyState.Missing, d.State); },
                d => { Assert.Equal("project:/req.inc", d.Key); Assert.Equal(CookDependencyState.Missing, d.State); });
            Assert.Empty(context.ConsumedSourceIds); // 不在は Include 消費ではない

            // 観測不能(ディレクトリ)は記録せず例外
            string denied = Path.Combine(_root, "denied.inc");
            Directory.CreateDirectory(denied);
            Assert.Throws<UnauthorizedAccessException>(() => context.TryOpenSource(denied, out _));
            Assert.Equal(4, context.SourceDependencies.Count);
        }
    }
}
