using System;
using System.Collections.Generic;
using System.IO;
using System.Reflection;
using System.Threading.Tasks;
using Xunit;
using ZenEditor.Core;
using ZenEditor.Core.Assets;
using ZenEditor.Operations;
using ZenEditor.Operations.Headless;
using ZenEditor.Operations.Contracts;
using ZenEditor.Operations.Headless.Handlers;

namespace ZenEditor.Tests
{
    /// <summary>
    /// CLI の失敗の案内(#57): 取り込み先のフォルダが無いときは原因どおりに言う / スキーマが無いときの案内が実際の置き場と作り方を指す。
    /// </summary>
    public sealed class CliMessageTests : IDisposable
    {
        private readonly string _dir = Path.Combine(Path.GetTempPath(), "ZenCliMessageTests_" + Guid.NewGuid().ToString("N"));
        private readonly ContentMount _mount;

        public CliMessageTests()
        {
            Directory.CreateDirectory(Path.Combine(_dir, "Meshes"));
            _mount = new ContentMount(new List<PathPair> { new() { RootPath = "/Game", ContentPath = _dir } });
        }

        public void Dispose()
        {
            try { Directory.Delete(_dir, recursive: true); } catch (IOException) { }
        }

        [Fact]
        public void ImportIntoAMissingFolder_SaysTheFolderIsMissing()
        {
            // 以前は取り込みの途中で「cannot write material M_x into /Game/Missing」になり、原因が分からなかった。
            OperationException error = Assert.Throws<OperationException>(() => AssetsImportHandler.RequireFolder(_mount, "/Game/Missing"));
            Assert.Equal(OperationExitCode.InvalidArguments, error.ExitCode);
            Assert.Contains("does not exist: /Game/Missing", error.Message);
            Assert.Contains(Path.Combine(_dir, "Missing"), error.Hint!.Replace('/', Path.DirectorySeparatorChar));
        }

        [Theory]
        [InlineData(false)]
        [InlineData(true)]
        public async Task ImportHandler_RejectsAMissingFolder_BeforeImporting(bool replace)
        {
            // ハンドラから確認が抜ける回帰を拾う(取り込みのサービスへは届かない)。
            string source = Path.Combine(_dir, "SM_Box.gltf");
            File.WriteAllText(source, "{}");
            IAssetImportService import = DispatchProxy.Create<IAssetImportService, UnexpectedCall>();
            var handler = new AssetsImportHandler(import, _mount);
            OperationException error = await Assert.ThrowsAsync<OperationException>(() => handler.HandleAsync(
                new AssetsImportRequest { Folder = "/Game/Missing", File = source, Replace = replace }, null!));
            Assert.Equal(OperationExitCode.InvalidArguments, error.ExitCode);
            Assert.Contains("does not exist", error.Message);
        }

        /// <summary>呼ばれたら失敗する取り込みのサービス(確認より先に取り込みが走ったことを検出する)。</summary>
        public class UnexpectedCall : DispatchProxy
        {
            protected override object? Invoke(MethodInfo? targetMethod, object?[]? args) =>
                throw new InvalidOperationException($"取り込みのサービスが呼ばれた: {targetMethod?.Name}");
        }

        [Fact]
        public void ImportIntoAnExistingFolder_IsAllowed()
        {
            AssetsImportHandler.RequireFolder(_mount, "/Game/Meshes");
            AssetsImportHandler.RequireFolder(_mount, "/Game/Meshes/");
            AssetsImportHandler.RequireFolder(_mount, "/Other/Unmounted"); // マウントの外は取り込み側に任せる
        }

        [Fact]
        public void MissingSchemaHint_PointsToTheFilesTheToolsRead()
        {
            // 以前は「Saved/Schema is generated」と案内していたが、読むのは Intermediate/Reflection、SchemaDump は --out が要る。
            string hint = SchemaHint.Missing;
            Assert.Contains(EditorPaths.ReflectionSchemaFile, hint);
            Assert.Contains(EditorPaths.ScriptSchemaFile, hint);
            Assert.Contains("--run=SchemaDump", hint);
            Assert.Contains("--out=", hint);
            Assert.DoesNotContain("--project", hint); // SchemaDump は --project を見ない(出力先は --out だけで決まる)
            Assert.Contains("Binaries/Managed", hint);
            Assert.DoesNotContain("Saved/Schema", hint);
        }
    }
}
