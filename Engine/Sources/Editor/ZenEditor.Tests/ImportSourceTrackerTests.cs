using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using Xunit;
using ZenEditor.Core.Assets;

namespace ZenEditor.Tests
{
    /// <summary>
    /// ソース外部更新検知の「対象と基準」(<see cref="ImportSourceTracker"/>)と封筒の取り込み記録(<see cref="AssetImportInfo"/>)。
    /// 固定するのは: (1) 封筒のスタンプだけで(台帳なし=別マシン取り込み)検知できる、(2) 封筒が台帳より新しければ封筒が勝つ
    /// (同僚が再インポートして VCS で届いた=尋ねない)、(3) 台帳が新しければ台帳が勝つ(ローカルの Ignore)、
    /// (4) スタンプの無い旧アセットは今の内容を基準に台帳へ黙って記録し、次の変更から検知する。
    /// </summary>
    public sealed class ImportSourceTrackerTests : IDisposable
    {
        private readonly string _dir = Path.Combine(Path.GetTempPath(), "ZenImportSourceTrackerTests", Guid.NewGuid().ToString("N"));

        public ImportSourceTrackerTests() => Directory.CreateDirectory(_dir);

        public void Dispose()
        {
            try { Directory.Delete(_dir, recursive: true); } catch (IOException) { }
        }

        private sealed class FakeRegistry : IAssetRegistry
        {
            public readonly List<ImportedAssetRecord> Imported = new();
            public IEnumerable<AssetRecord> Enumerate() => Imported.Select(i => new AssetRecord(i.Path, i.AssetId, i.TypeId));
            public IEnumerable<ImportedAssetRecord> EnumerateImported() => Imported.ToList();
            public bool TryGetAsset(string virtualPath, out AssetRecord record) { record = default; return false; }
            public bool TryGetAsset(AssetId id, out AssetRecord record) { record = default; return false; }
        }

        private sealed class FakeMount : IContentMount
        {
            public readonly Dictionary<string, string> Map = new();
            public IReadOnlyList<PathPair> Roots => Array.Empty<PathPair>();
            public bool TryResolve(string virtualPath, out string filePath) => Map.TryGetValue(virtualPath, out filePath!);
        }

        private sealed class Fixture
        {
            public readonly ImportLedger Ledger = new(filePath: null);
            public readonly FakeRegistry Registry = new();
            public readonly FakeMount Mount = new();
            public readonly SourceRootRegistry Roots = new();
            public readonly Dictionary<string, AssetImportInfo?> InfoByReal = new(StringComparer.OrdinalIgnoreCase);
            public readonly ImportSourceTracker Tracker;

            public Fixture(Func<string, bool>? isScene = null)
            {
                Tracker = new ImportSourceTracker(Ledger, Registry, Mount, Roots, isScene ?? (_ => false),
                    real => InfoByReal.TryGetValue(real, out AssetImportInfo? info) ? info : null);
            }
        }

        private string WriteSource(string name, string content)
        {
            string path = Path.Combine(_dir, name);
            File.WriteAllText(path, content);
            return path;
        }

        /// <summary>索引に「source から作られたアセット」を 1 件足す(実ファイルは中身不問。封筒の記録は InfoByReal で差し込む)。</summary>
        private static void AddAsset(Fixture f, string virtualPath, string realPath, string source, AssetImportInfo? info)
        {
            File.WriteAllText(realPath, "asset");
            f.Registry.Imported.Add(new ImportedAssetRecord(virtualPath, AssetId.New(), new AssetTypeId(1), source));
            f.Mount.Map[virtualPath] = realPath;
            f.InfoByReal[realPath] = info;
        }

        private static IReadOnlyList<ImportLedgerEntry> OutOfDate(Fixture f) =>
            f.Tracker.Gather().Where(e => e.IsOutOfDate()).ToList();

        [Fact]
        public void Stamp_RoundTrip_ThroughEnvelopeJson()
        {
            string src = WriteSource("a.png", "pixels");
            AssetImportInfo info = AssetImportInfo.Stamp(src, new SceneImportOptions { CreateSubfolder = false }, roots: null);
            Assert.True(info.HasStamp);
            Assert.Equal(new FileInfo(src).Length, info.SourceSize);
            Assert.NotNull(info.OptionsJson);

            AssetImportInfo? parsed = AssetImportInfo.TryParse(System.Text.Json.JsonSerializer.Serialize(info));
            Assert.NotNull(parsed);
            Assert.Equal(info.SourceHash, parsed!.SourceHash);
            Assert.Equal(info.Source, parsed.Source);

            // 旧記録(Source だけ)/無関係な JSON/壊れた JSON。
            Assert.False(AssetImportInfo.TryParse("{\"Source\":\"x\"}")!.HasStamp);
            Assert.Null(AssetImportInfo.TryParse("{\"Foo\":1}"));
            Assert.Null(AssetImportInfo.TryParse("{not json"));
        }

        [Fact]
        public void EnvelopeStampOnly_NoLedger_DetectsSourceChange()
        {
            var f = new Fixture();
            string src = WriteSource("a.png", "v1");
            AddAsset(f, "/Game/A.znasset", Path.Combine(_dir, "A.znasset"), src, AssetImportInfo.Stamp(src, null, null));

            Assert.Empty(OutOfDate(f)); // 取り込み直後 = 一致
            Assert.True(f.Ledger.TryGet(src, out ImportLedgerEntry cached)); // 台帳 = 封筒のキャッシュ
            Assert.Equal("/Game", cached.TargetFolder);
            Assert.Equal("/Game/A.znasset", cached.PrimaryAsset);

            File.WriteAllText(src, "v2 (edited outside)");
            IReadOnlyList<ImportLedgerEntry> changed = OutOfDate(f);
            Assert.Single(changed);
            Assert.False(changed[0].IsScene);
        }

        [Fact]
        public void EnvelopeNewerThanLedger_EnvelopeWins_NoPrompt()
        {
            var f = new Fixture();
            string src = WriteSource("a.png", "v1");
            // ローカル台帳は v1 で取り込んだ記録(古い)。
            var local = new ImportLedgerEntry { Source = src, TargetFolder = "/Game", PrimaryAsset = "/Game/A.znasset", ImportedAtUtc = DateTime.UtcNow.AddDays(-1) };
            Assert.True(local.TryStamp());
            f.Ledger.Record(local);

            // 同僚が v2 で再インポートしたアセット+ソースが VCS で届いた。
            File.WriteAllText(src, "v2");
            AddAsset(f, "/Game/A.znasset", Path.Combine(_dir, "A.znasset"), src, AssetImportInfo.Stamp(src, null, null));

            Assert.Empty(OutOfDate(f));
            Assert.True(f.Ledger.TryGet(src, out ImportLedgerEntry updated));
            Assert.Equal(AssetHash.OfFileHex(src), updated.SourceHash, ignoreCase: true);
        }

        [Fact]
        public void LedgerNewerThanEnvelope_LedgerWins_IgnoreSticks()
        {
            var f = new Fixture();
            string src = WriteSource("a.png", "v1");
            AssetImportInfo envelope = AssetImportInfo.Stamp(src, null, null) with { ImportedAtUtc = DateTime.UtcNow.AddDays(-1) };
            AddAsset(f, "/Game/A.znasset", Path.Combine(_dir, "A.znasset"), src, envelope);

            File.WriteAllText(src, "v2 (edited)");
            Assert.Single(OutOfDate(f));

            // 「Ignore」= 今の内容を基準として台帳へ(封筒は触らない)。
            Assert.True(f.Ledger.TryGet(src, out ImportLedgerEntry entry));
            Assert.True(entry.TryStamp());
            entry.ImportedAtUtc = DateTime.UtcNow;
            f.Ledger.Record(entry);

            Assert.Empty(OutOfDate(f));
            File.WriteAllText(src, "v3 (longer so size differs; same-size+same-mtime is the documented cheap gate)");
            Assert.Single(OutOfDate(f)); // 次の変更からはまた検知
        }

        [Fact]
        public void LegacyEnvelope_WithoutStamp_SeedsBaselineSilently()
        {
            var f = new Fixture(isScene: s => s.EndsWith(".fbx", StringComparison.OrdinalIgnoreCase));
            string src = WriteSource("tree.fbx", "v1");
            var legacy = new AssetImportInfo { Source = src }; // 旧記録: Source だけ
            AddAsset(f, "/Game/Tree/Tree.znasset", Path.Combine(_dir, "Tree.znasset"), src, legacy);
            AddAsset(f, "/Game/Tree/Textures/T_Bark.znasset", Path.Combine(_dir, "T_Bark.znasset"), src, legacy);

            Assert.Empty(OutOfDate(f)); // 初回 = 基準が無いので尋ねない(今を基準に記録)
            Assert.True(f.Ledger.TryGet(src, out ImportLedgerEntry seeded));
            Assert.True(seeded.IsScene);
            Assert.Equal("/Game/Tree", seeded.TargetFolder); // いちばん浅い親 = シーンの取り込み先
            Assert.Equal(string.Empty, seeded.PrimaryAsset);

            File.WriteAllText(src, "v2 (edited)");
            Assert.Single(OutOfDate(f));
        }

        [Fact]
        public void ProjectRelativeSource_ResolvesOnAnotherCheckout()
        {
            // マシン A: Project/ と RawAssets/ の兄弟構成で取り込み → 封筒には "../RawAssets/tree.fbx" が刻まれる。
            string projA = Path.Combine(_dir, "A", "Project");
            string rawA = Path.Combine(_dir, "A", "RawAssets");
            Directory.CreateDirectory(projA);
            Directory.CreateDirectory(rawA);
            string srcA = Path.Combine(rawA, "tree.fbx");
            File.WriteAllText(srcA, "v1");
            var rootsA = new SourceRootRegistry { ProjectRoot = projA };
            AssetImportInfo stamped = AssetImportInfo.Stamp(srcA, null, rootsA);
            Assert.Equal("../RawAssets/tree.fbx", stamped.Source);

            // マシン B: 別の場所にチェックアウト。封筒はそのまま、ソースは B 側の RawAssets を指す。
            string projB = Path.Combine(_dir, "B", "Project");
            string rawB = Path.Combine(_dir, "B", "RawAssets");
            Directory.CreateDirectory(projB);
            Directory.CreateDirectory(rawB);
            string srcB = Path.Combine(rawB, "tree.fbx");
            File.WriteAllText(srcB, "v1");
            var f = new Fixture();
            f.Roots.ProjectRoot = projB;
            AddAsset(f, "/Game/Tree.znasset", Path.Combine(_dir, "Tree.znasset"), stamped.Source, stamped);

            Assert.Empty(OutOfDate(f)); // 同内容 = 一致
            Assert.True(f.Ledger.TryGet(srcB, out ImportLedgerEntry entry)); // 台帳キーは B の絶対パス
            Assert.Equal(Path.GetFullPath(srcB), Path.GetFullPath(entry.Source));

            File.WriteAllText(srcB, "v2 (edited on B)");
            Assert.Single(OutOfDate(f));
        }

        [Fact]
        public void UnmappedNamedRoot_IsSkippedSilently()
        {
            var f = new Fixture();
            var info = new AssetImportInfo { Source = "root://ArtDepot/x.png", SourceHash = "abc", SourceSize = 1 };
            AddAsset(f, "/Game/X.znasset", Path.Combine(_dir, "X.znasset"), info.Source, info);
            Assert.Empty(OutOfDate(f));
            Assert.Empty(f.Tracker.KnownSources());
        }

        [Fact]
        public void KnownSources_UnionOfLedgerAndRegistry()
        {
            var f = new Fixture();
            string a = WriteSource("a.png", "a");
            string b = WriteSource("b.png", "b");
            f.Ledger.Record(new ImportLedgerEntry { Source = a });
            AddAsset(f, "/Game/B.znasset", Path.Combine(_dir, "B.znasset"), b, AssetImportInfo.Stamp(b, null, null));

            Assert.Equal(2, f.Tracker.KnownSources().Count);
            Assert.True(f.Tracker.IsKnownSource(a));
            Assert.True(f.Tracker.IsKnownSource(b.Replace('/', '\\')));
            Assert.False(f.Tracker.IsKnownSource(Path.Combine(_dir, "c.png")));
        }
    }
}
