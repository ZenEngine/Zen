using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Reflection;
using System.Threading;
using System.Threading.Tasks;
using Xunit;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.Operations;
using ZenEditor.Operations.Contracts;
using ZenEditor.Operations.Headless.Handlers;

namespace ZenEditor.Tests
{
    /// <summary>
    /// 取り込みの警告が assets import の応答の診断に載る(#72)/ 運べなかったものがログへ出る(その届け先)。
    /// </summary>
    public sealed class ImportDiagnosticsTests : IDisposable
    {
        private readonly string _dir = Path.Combine(Path.GetTempPath(), "ZenImportDiagnosticsTests_" + Guid.NewGuid().ToString("N"));
        private readonly ContentMount _mount;

        public ImportDiagnosticsTests()
        {
            Directory.CreateDirectory(Path.Combine(_dir, "Chars"));
            _mount = new ContentMount(new List<PathPair> { new() { RootPath = "/Game", ContentPath = _dir } });
        }

        public void Dispose()
        {
            try { Directory.Delete(_dir, recursive: true); } catch (IOException) { }
        }

        [Fact]
        public async Task ImportWarnings_AreReportedAsDiagnostics_OnlyWhileImporting()
        {
            var log = new LogService();
            string source = Path.Combine(_dir, "Hero.fbx");
            File.WriteAllText(source, "");
            LoggingImport.Log = log;
            IAssetImportService import = DispatchProxy.Create<IAssetImportService, LoggingImport>();
            var handler = new AssetsImportHandler(import, _mount, log);
            var context = new OperationContext(default);

            log.Log(LogLevel.Warning, "before import", category: "LogImport");
            AssetsImportResponse response = await handler.HandleAsync(
                new AssetsImportRequest { Folder = "/Game/Chars", File = source }, context);
            log.Log(LogLevel.Warning, "after import", category: "LogImport");

            Assert.Equal("/Game/Chars/Hero", response.AssetPath);
            Assert.Equal(
                new[] { (DiagnosticLevel.Warning, "FBX import: texture not found: T_Hero.png"), (DiagnosticLevel.Error, "broken") },
                context.Diagnostics.Select(d => (d.Level, d.Message)).ToArray());
        }

        [Fact]
        public async Task LogCapture_FollowsTheAsyncFlow_AndEndsOnDispose()
        {
            var log = new LogService();
            var captured = new List<string>();
            Assert.False(LogCapture.IsCapturing);
            using (LogCapture.Begin(log, entry => captured.Add(entry.Message)))
            {
                Assert.True(LogCapture.IsCapturing);
                await Task.Yield();
                log.Log(LogLevel.Warning, "after await");                  // await の後も同じ流れ
                await Task.Run(() => log.Log(LogLevel.Warning, "in task")); // Task.Run の中へも続く
            }
            Assert.False(LogCapture.IsCapturing);
            log.Log(LogLevel.Warning, "after dispose");
            Assert.Equal(new[] { "after await", "in task" }, captured);
        }

        [Fact]
        public void ComposeGaps_AreLoggedAsImportWarnings()
        {
            var log = new LogService();
            var result = new SceneAssetComposeResult();
            result.AddGap("skin は未対応(スタティックメッシュとして取り込んだ)");
            result.LogGaps(log);
            LogEntry entry = Assert.Single(log.Snapshot());
            Assert.Equal(LogLevel.Warning, entry.Level);
            Assert.Equal("LogImport", entry.Category);
            Assert.Contains("skin は未対応", entry.Message);
        }

        /// <summary>取り込みの途中で情報・警告・エラーをログへ出し、取り込んだ先を返すだけの取り込みのサービス。</summary>
        public class LoggingImport : DispatchProxy
        {
            public static ILogService? Log;

            protected override object? Invoke(MethodInfo? targetMethod, object?[]? args)
            {
                if (targetMethod?.Name != nameof(IAssetImportService.ImportIntoAsync))
                {
                    throw new InvalidOperationException($"想定外の呼び出し: {targetMethod?.Name}");
                }
                // 同時に動く別の処理(実行の文脈を引き継がない別スレッド)のログは、この取り込みの診断に混ぜない。
                using (ExecutionContext.SuppressFlow())
                {
                    Task.Run(() => Log!.Log(LogLevel.Warning, "unrelated background warning", category: "LogThumbnail")).Wait();
                }
                Log!.Log(LogLevel.Info, "progress", category: "LogImport");
                Log.Log(LogLevel.Warning, "FBX import: texture not found: T_Hero.png", category: "LogImport");
                Log.Log(LogLevel.Error, "broken", category: "LogImport");
                return Task.FromResult<string?>("/Game/Chars/Hero");
            }
        }
    }
}
