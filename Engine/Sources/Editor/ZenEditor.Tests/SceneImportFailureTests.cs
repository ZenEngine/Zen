using System;
using System.Collections.Generic;
using System.IO;
using System.Threading.Tasks;
using Xunit;
using ZenEditor.Core;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;

namespace ZenEditor.Tests
{
    /// <summary>
    /// <see cref="AssetImportService.ImportSceneAsync"/> の失敗は理由付きの <see cref="AssetImportException"/> になる
    /// (以前は 4 経路とも理由なしの null で、CLI は「importer/tool error or no scene manifest」としか言えなかった)。
    /// 外部インポータは cmd.exe で代用する(<see cref="ImportOverwriteTests.FakeExternalImporter"/> と同じ流儀)。
    /// </summary>
    public sealed class SceneImportFailureTests : IDisposable
    {
        private readonly string _tmp;
        private readonly string _contentRoot;
        private readonly string _outDir;
        private readonly string _source;

        public SceneImportFailureTests()
        {
            _tmp = Path.Combine(Path.GetTempPath(), "ZenSceneImportFailure_" + Guid.NewGuid().ToString("N"));
            _contentRoot = Path.Combine(_tmp, "Content");
            _outDir = Path.Combine(_tmp, "Out");
            Directory.CreateDirectory(_contentRoot);
            Directory.CreateDirectory(_outDir);
            _source = Path.Combine(_tmp, "scene.fakescene");
            File.WriteAllText(_source, "fake");
        }

        [Fact]
        public async Task MissingSourceThrowsWithPath()
        {
            AssetImportService svc = await MakeServiceAsync(new CommandImporter(_outDir, "exit 0"));
            string missing = Path.Combine(_tmp, "nope.fakescene");
            AssetImportException ex = await Assert.ThrowsAsync<AssetImportException>(() => svc.ImportSceneAsync("/TestRoot", missing));
            Assert.Contains("not found", ex.Message);
            Assert.Contains(missing, ex.Message);
        }

        [Fact]
        public async Task UnknownExtensionThrowsWithExtension()
        {
            AssetImportService svc = await MakeServiceAsync(new CommandImporter(_outDir, "exit 0"));
            string other = Path.Combine(_tmp, "scene.unknownscene");
            File.WriteAllText(other, "fake");
            AssetImportException ex = await Assert.ThrowsAsync<AssetImportException>(() => svc.ImportSceneAsync("/TestRoot", other));
            Assert.Contains(".unknownscene", ex.Message);
        }

        [Fact]
        public async Task MissingImporterExecutableThrowsWithToolPath()
        {
            string exe = Path.Combine(_tmp, "NoSuchImporter.exe");
            AssetImportService svc = await MakeServiceAsync(new CommandImporter(_outDir, "exit 0", executable: exe));
            AssetImportException ex = await Assert.ThrowsAsync<AssetImportException>(() => svc.ImportSceneAsync("/TestRoot", _source));
            Assert.Contains("not found", ex.Message);
            Assert.Contains(exe, ex.Message);
        }

        [Fact]
        public async Task ImporterExitCodeFailureCarriesStderr()
        {
            AssetImportService svc = await MakeServiceAsync(new CommandImporter(_outDir, "echo tool-said-boom 1>&2 & exit 3"));
            AssetImportException ex = await Assert.ThrowsAsync<AssetImportException>(() => svc.ImportSceneAsync("/TestRoot", _source));
            Assert.Contains("tool-said-boom", ex.Message);
            Assert.Contains(_source, ex.Message);
        }

        [Fact]
        public async Task UnreadableManifestThrows()
        {
            File.WriteAllText(Path.Combine(_outDir, FbxSceneManifest.FileName), "{ not json");
            AssetImportService svc = await MakeServiceAsync(new CommandImporter(_outDir, "exit 0"));
            AssetImportException ex = await Assert.ThrowsAsync<AssetImportException>(() => svc.ImportSceneAsync("/TestRoot", _source));
            Assert.Contains(FbxSceneManifest.FileName, ex.Message);
        }

        // ===== 道具 =====

        private async Task<AssetImportService> MakeServiceAsync(IExternalAssetImporter importer)
        {
            var reg = new AssetImporterRegistry();
            reg.RegisterImporter(importer);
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

        /// <summary>cmd.exe で任意のコマンド行を実行する外部インポータ(.fakescene だけを受け持つ)。</summary>
        private sealed class CommandImporter : IExternalAssetImporter
        {
            private readonly string _outputDirectory;
            private readonly string _commandLine;
            private readonly string? _executable;

            public CommandImporter(string outputDirectory, string commandLine, string? executable = null)
            {
                _outputDirectory = outputDirectory;
                _commandLine = commandLine;
                _executable = executable;
            }

            public int Priority => 0;

            public bool CanImport(string fileExtension) =>
                string.Equals(fileExtension, ".fakescene", StringComparison.OrdinalIgnoreCase);

            public object? CreateDefaultOptions() => null;

            public ExternalImportCommand BuildCommand(AssetImportContext context) => new(
                _executable ?? Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.System), "cmd.exe"),
                new[] { "/c", _commandLine },
                _outputDirectory,
                _outputDirectory);
        }

        public void Dispose()
        {
            try { Directory.Delete(_tmp, recursive: true); } catch { }
        }
    }
}
