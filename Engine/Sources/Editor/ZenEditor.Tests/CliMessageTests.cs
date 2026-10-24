using System;
using System.Collections.Generic;
using System.IO;
using Xunit;
using ZenEditor.Core;
using ZenEditor.Core.Assets;
using ZenEditor.Operations;
using ZenEditor.Operations.Headless;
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
            Assert.DoesNotContain("Saved/Schema", hint);
        }
    }
}
