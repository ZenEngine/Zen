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
    /// AssetSystemV2 N6: Asset Index(Type/GUID/Name/Links のみ・payload は索引更新時だけ開く)。
    /// stat 差分の増分更新・ディスク永続・dangling 検出・参照グラフの索引読みを検証する。
    /// </summary>
    [Collection("EditorPaths")]
    public sealed class AssetIndexServiceTests : IDisposable
    {
        private readonly string _root;

        public AssetIndexServiceTests()
        {
            _root = Path.Combine(Path.GetTempPath(), "zen-index-" + Guid.NewGuid().ToString("N"));
            Directory.CreateDirectory(_root);
            string projectFile = Path.Combine(_root, "Test.znproj");
            File.WriteAllText(projectFile, "{}");
            EditorPaths.ConfigureForProject(_root, projectFile); // IntermediateDir(キャッシュ置き場)
        }

        public void Dispose()
        {
            try { Directory.Delete(_root, recursive: true); } catch (IOException) { }
        }

        private sealed class FakeRegistry : IAssetRegistry
        {
            public readonly Dictionary<AssetId, AssetRecord> Records = new();
            public IEnumerable<AssetRecord> Enumerate() => Records.Values;
            public bool TryGetAsset(string virtualPath, out AssetRecord record)
            {
                record = Records.Values.FirstOrDefault(r => r.Path == virtualPath);
                return record.AssetId.IsValid;
            }
            public bool TryGetAsset(AssetId id, out AssetRecord record) => Records.TryGetValue(id, out record);
        }

        private sealed class FakeMount : IContentMount
        {
            public readonly Dictionary<string, string> Map = new();
            public IReadOnlyList<PathPair> Roots => Array.Empty<PathPair>();
            public bool TryResolve(string virtualPath, out string filePath) => Map.TryGetValue(virtualPath, out filePath!);
        }

        /** ImportMap(Hard)+RegistryMeta 名を持つ最小 .znasset を書く。 */
        private string WriteAsset(FakeRegistry registry, FakeMount mount,
            string name, AssetId id, params AssetId[] imports)
        {
            var header = new AssetFileHeader
            {
                AssetId = id,
                AssetTypeId = new AssetTypeId(0x1234),
                RegistryMeta = new ZenEditor.Core.Serialization.FieldTaggedSerializer()
                    .SerializeRuntime(new AssetRegistryMeta { Name = name }),
            };
            header.Imports.AddRange(imports.Select(i => new AssetImport(i, AssetRefKind.Hard)));
            string real = Path.Combine(_root, name + ".znasset");
            AssetFile.Save(real, header, ReadOnlySpan<byte>.Empty);
            string virtualPath = "/Game/" + name + AssetFile.Extension; // 索引は .znasset のみ対象
            registry.Records[id] = new AssetRecord(virtualPath, id, new AssetTypeId(0x1234));
            mount.Map[virtualPath] = real;
            return real;
        }

        [Fact]
        public async Task Refresh_IndexesNameAndLinks_AndDetectsDangling()
        {
            var registry = new FakeRegistry();
            var mount = new FakeMount();
            var missing = AssetId.New(); // 索引に存在しない参照先(dangling)
            var texId = AssetId.New();
            var matId = AssetId.New();
            WriteAsset(registry, mount, "T_albedo", texId);
            WriteAsset(registry, mount, "M_wall", matId, texId, missing);

            var index = new AssetIndexService(registry, mount);
            IReadOnlyList<AssetIndexService.Entry> entries = await index.RefreshAsync();

            Assert.Equal(2, entries.Count);
            AssetIndexService.Entry material = entries.Single(e => e.Id == matId);
            Assert.Equal("M_wall", material.Name); // RegistryMeta 由来(payload は開いていない)
            Assert.Equal(new[] { texId, missing }.ToHashSet(), material.Links.ToHashSet());
            Assert.Equal("M_wall", index.NameOf(matId));

            (AssetId source, AssetId target) = Assert.Single(index.FindDanglingLinks());
            Assert.Equal(matId, source);
            Assert.Equal(missing, target);
        }

        [Fact]
        public async Task Refresh_UnchangedFiles_AreNotRescanned_AndCachePersists()
        {
            var registry = new FakeRegistry();
            var mount = new FakeMount();
            var id = AssetId.New();
            string real = WriteAsset(registry, mount, "T_a", id);

            var index = new AssetIndexService(registry, mount);
            _ = await index.RefreshAsync();

            // 別インスタンス(エディタ再起動の模擬)= ディスクキャッシュから復元され、stat 一致なら再読しない。
            var reopened = new AssetIndexService(registry, mount);
            IReadOnlyList<AssetIndexService.Entry> entries = await reopened.RefreshAsync();
            Assert.Equal("T_a", entries.Single().Name);

            // 変更(mtime/サイズ変化)は再スキャンで Links に反映される。
            var linked = AssetId.New();
            registry.Records.Remove(id);
            mount.Map.Remove("/Game/T_a" + AssetFile.Extension);
            File.Delete(real);
            WriteAsset(registry, mount, "T_a", id, linked);
            entries = await reopened.RefreshAsync();
            Assert.Equal(linked, entries.Single(e => e.Id == id).Links.Single());
        }

        [Fact]
        public async Task ReferenceService_BuildsGraphFromIndexOnly()
        {
            var registry = new FakeRegistry();
            var mount = new FakeMount();
            var texId = AssetId.New();
            var matId = AssetId.New();
            WriteAsset(registry, mount, "T_albedo", texId);
            WriteAsset(registry, mount, "M_wall", matId, texId);

            var service = new AssetReferenceService(new AssetIndexService(registry, mount));
            AssetReferenceSnapshot snapshot = await service.BuildSnapshotAsync();

            Assert.Equal(texId, Assert.Single(snapshot.GetDependencies(matId)));
            Assert.Equal(matId, Assert.Single(snapshot.GetReferencers(texId)));
            Assert.Equal("/Game/M_wall" + AssetFile.Extension, snapshot.Records[matId].Path);
        }
    }
}
