using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Threading.Tasks;
using Xunit;
using ZenEditor.Core;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;

namespace ZenEditor.Tests
{
    /// <summary>
    /// 再インポート採用の上書き規則(<see cref="AssetImportService"/> の AdoptProducedAssets):
    ///  - 対象フォルダに同名の native-opaque アセットが既にある → 「name 2」重複を作らず
    ///    <b>既存 AssetId を引き継いでバイト上書き</b>(参照が生き続ける)
    ///  - tagged payload(C# 系=編集され得る)は上書きせず従来の衝突リネームへ落ちる
    ///  - 既存に無い生成物は従来どおり新規採用
    /// 外部インポータは no-op プロセス(cmd /c exit 0)+事前生成した出力ディレクトリで代用する。
    /// </summary>
    public sealed class ImportOverwriteTests : IDisposable
    {
        private static readonly AssetTypeId NativeTypeId = AssetTypeId.Hash("Zen.AnimClip"); // 'ANIM'(native-opaque の代表)

        private readonly string _tmp;
        private readonly string _contentRoot; // 仮想 /TestRoot の実体
        private readonly string _outDir;      // 外部インポータの出力(採用元。コンテンツルート外)
        private readonly string _source;      // インポート元ソースファイル

        public ImportOverwriteTests()
        {
            _tmp = Path.Combine(Path.GetTempPath(), "ZenImportOverwrite_" + Guid.NewGuid().ToString("N"));
            _contentRoot = Path.Combine(_tmp, "Content");
            _outDir = Path.Combine(_tmp, "Out");
            Directory.CreateDirectory(_contentRoot);
            Directory.CreateDirectory(_outDir);
            _source = Path.Combine(_tmp, "source.fakefbx");
            File.WriteAllText(_source, "fake");
        }

        [Fact]
        public async Task Reimport_SameName_NativeOpaque_OverwritesPreservingAssetId()
        {
            // 既存: native-opaque(payload が 'ZTFS' でない)の clip.znasset。
            var existingId = AssetId.New();
            WriteEnvelope(Path.Combine(_contentRoot, "clip.znasset"), existingId, NativeTypeId,
                payload: new byte[] { 1, 2, 3, 4, 5 });

            // 生成物: 同名(別 GUID・新 payload)+ 既存に無い新規ファイル。
            var producedId = AssetId.New();
            WriteEnvelope(Path.Combine(_outDir, "clip.znasset"), producedId, NativeTypeId,
                payload: new byte[] { 9, 9, 9, 9, 9, 9 });
            WriteEnvelope(Path.Combine(_outDir, "extra.znasset"), AssetId.New(), NativeTypeId,
                payload: new byte[] { 7, 7, 7, 7 });

            AssetImportService svc = await MakeServiceAsync();
            string? adopted = svc.ImportInto("/TestRoot", _source);

            Assert.NotNull(adopted);
            // 「clip 2」は作られない(clip / extra の 2 ファイルだけ)。
            string[] files = Directory.GetFiles(_contentRoot, "*.znasset")
                .Select(Path.GetFileName).OrderBy(x => x).ToArray()!;
            Assert.Equal(new[] { "clip.znasset", "extra.znasset" }, files);

            // 上書き後も AssetId は既存のまま・payload は新しい方。
            string clipReal = Path.Combine(_contentRoot, "clip.znasset");
            Assert.True(AssetFile.TryReadHeader(clipReal, out AssetFileHeader header));
            Assert.Equal(existingId, header.AssetId);
            Assert.Equal(new byte[] { 9, 9, 9, 9, 9, 9 }, AssetFile.ReadPayload(clipReal, header));
        }

        [Fact]
        public async Task Reimport_SameName_TaggedPayload_IsNotOverwritten()
        {
            // 既存: tagged payload('ZTFS' 先頭)= C# 系。編集され得るので上書き対象外。
            var existingId = AssetId.New();
            WriteEnvelope(Path.Combine(_contentRoot, "clip.znasset"), existingId, NativeTypeId,
                payload: new byte[] { 0x5A, 0x54, 0x46, 0x53, 1, 2 }); // 'ZTFS'

            WriteEnvelope(Path.Combine(_outDir, "clip.znasset"), AssetId.New(), NativeTypeId,
                payload: new byte[] { 9, 9, 9, 9 });

            AssetImportService svc = await MakeServiceAsync();
            Assert.NotNull(svc.ImportInto("/TestRoot", _source));

            // 既存は無傷・生成物は衝突リネームで採用(従来動作)。
            string clipReal = Path.Combine(_contentRoot, "clip.znasset");
            Assert.True(AssetFile.TryReadHeader(clipReal, out AssetFileHeader header));
            Assert.Equal(existingId, header.AssetId);
            Assert.Equal(new byte[] { 0x5A, 0x54, 0x46, 0x53, 1, 2 }, AssetFile.ReadPayload(clipReal, header));
            Assert.Equal(2, Directory.GetFiles(_contentRoot, "clip*.znasset").Length);
        }

        [Fact]
        public async Task Reimport_SameName_DifferentAssetType_IsNotOverwritten()
        {
            // 同名でも型が違えば別物 — 上書きせず衝突リネームに落とす(誤破壊防止)。
            var existingId = AssetId.New();
            WriteEnvelope(Path.Combine(_contentRoot, "clip.znasset"), existingId, AssetTypeId.Hash("Zen.Skeleton"), // 'SKEL'
                payload: new byte[] { 1, 2, 3, 4 });

            WriteEnvelope(Path.Combine(_outDir, "clip.znasset"), AssetId.New(), NativeTypeId,
                payload: new byte[] { 9, 9, 9, 9 });

            AssetImportService svc = await MakeServiceAsync();
            Assert.NotNull(svc.ImportInto("/TestRoot", _source));

            string clipReal = Path.Combine(_contentRoot, "clip.znasset");
            Assert.True(AssetFile.TryReadHeader(clipReal, out AssetFileHeader header));
            Assert.Equal(existingId, header.AssetId);
            Assert.Equal(2, Directory.GetFiles(_contentRoot, "clip*.znasset").Length);
        }

        // ===== 道具 =====

        private static void WriteEnvelope(string path, AssetId id, AssetTypeId typeId, byte[] payload)
        {
            var header = new AssetFileHeader { AssetId = id, AssetTypeId = typeId };
            AssetFile.Save(path, header, payload);
        }

        private async Task<AssetImportService> MakeServiceAsync()
        {
            var reg = new AssetImporterRegistry();
            reg.RegisterImporter(new FakeExternalImporter(_outDir));
            var roots = new SourceRootRegistry();
            var mount = new ContentMount(new List<PathPair>
            {
                new() { RootPath = "/TestRoot", ContentPath = _contentRoot },
            });
            var db = new ContentDatabase(mount, new ManagedDirectoryEnumerator(), sync: null);
            await db.ScanAsync();
            var types = new AssetTypeRegistry();
            var serializer = new AssetSerializer(types);
            var manager = new AssetManager(serializer, db, mount, db, new AssetSessionRegistry());
            return new AssetImportService(reg, roots, db, mount, serializer, manager);
        }

        /// <summary>no-op プロセスを起動し、事前生成済みの出力ディレクトリを「生成物」として返す外部インポータ。</summary>
        internal sealed class FakeExternalImporter : IExternalAssetImporter // SkeletonAnimSourceTests も使う
        {
            private readonly string _outputDirectory;

            public FakeExternalImporter(string outputDirectory) => _outputDirectory = outputDirectory;

            public int Priority => 0;

            public bool CanImport(string fileExtension) =>
                string.Equals(fileExtension, ".fakefbx", StringComparison.OrdinalIgnoreCase);

            public object? CreateDefaultOptions() => null;

            public ExternalImportCommand BuildCommand(AssetImportContext context) => new(
                Environment.GetEnvironmentVariable("ComSpec") ?? @"C:\Windows\System32\cmd.exe",
                new[] { "/c", "exit", "0" },
                _outputDirectory,
                _outputDirectory);
        }

        public void Dispose()
        {
            try { Directory.Delete(_tmp, recursive: true); } catch { }
        }
    }
}
