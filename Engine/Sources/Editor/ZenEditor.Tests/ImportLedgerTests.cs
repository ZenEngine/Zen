using System;
using System.IO;
using System.Linq;
using Xunit;
using ZenEditor.Core.Assets;

namespace ZenEditor.Tests
{
    /// <summary>
    /// インポート台帳(<see cref="ImportLedger"/>)と設定 JSON(<see cref="ImportOptionsJson"/>)。
    /// 「ソース外部更新の検知」は size/mtime 足切り + ハッシュ確定なので、mtime だけ変わって内容が同じ
    /// (SVN update でよくある)を誤検知しないことを固定する。
    /// </summary>
    public sealed class ImportLedgerTests : IDisposable
    {
        private readonly string _dir = Path.Combine(Path.GetTempPath(), "ZenImportLedgerTests", Guid.NewGuid().ToString("N"));

        public ImportLedgerTests() => Directory.CreateDirectory(_dir);

        public void Dispose()
        {
            try { Directory.Delete(_dir, recursive: true); } catch (IOException) { }
        }

        private string WriteSource(string name, string content)
        {
            string path = Path.Combine(_dir, name);
            File.WriteAllText(path, content);
            return path;
        }

        [Fact]
        public void Stamp_Then_NotOutOfDate()
        {
            string src = WriteSource("a.fbx", "hello");
            var entry = new ImportLedgerEntry { Source = src, TargetFolder = "/Game/A", IsScene = true };
            Assert.True(entry.TryStamp());
            Assert.False(entry.IsOutOfDate());
        }

        [Fact]
        public void ContentChange_IsOutOfDate()
        {
            string src = WriteSource("a.fbx", "hello");
            var entry = new ImportLedgerEntry { Source = src };
            Assert.True(entry.TryStamp());
            File.WriteAllText(src, "hello world");
            Assert.True(entry.IsOutOfDate());
        }

        [Fact]
        public void MtimeOnlyChange_SameContent_IsNotOutOfDate()
        {
            string src = WriteSource("a.fbx", "hello");
            var entry = new ImportLedgerEntry { Source = src };
            Assert.True(entry.TryStamp());
            File.SetLastWriteTimeUtc(src, entry.SourceModifiedUtc.AddMinutes(5)); // SVN update 相当(内容同一)
            Assert.False(entry.IsOutOfDate());
        }

        [Fact]
        public void MissingSource_IsNotOutOfDate()
        {
            string src = WriteSource("a.fbx", "hello");
            var entry = new ImportLedgerEntry { Source = src };
            Assert.True(entry.TryStamp());
            File.Delete(src);
            Assert.False(entry.IsOutOfDate()); // 再リンクは別問題。再インポート提案はしない
        }

        [Fact]
        public void Record_Persists_And_Reloads_CaseInsensitive()
        {
            string file = Path.Combine(_dir, "ledger.json");
            string src = WriteSource("Mesh.fbx", "x");
            var ledger = new ImportLedger(file);
            var entry = new ImportLedgerEntry { Source = src, TargetFolder = "/Game/Mesh", IsScene = true, OptionsJson = "{\"a\":1}" };
            entry.TryStamp();
            ledger.Record(entry);

            var reloaded = new ImportLedger(file);
            Assert.Single(reloaded.Entries);
            Assert.True(reloaded.TryGet(src.ToUpperInvariant(), out ImportLedgerEntry got));
            Assert.Equal("/Game/Mesh", got.TargetFolder);
            Assert.True(got.IsScene);
            Assert.Equal("{\"a\":1}", got.OptionsJson);
            Assert.Equal(entry.SourceHash, got.SourceHash);

            reloaded.Remove(src);
            Assert.Empty(new ImportLedger(file).Entries);
        }

        [Fact]
        public void FindOutOfDate_ReturnsOnlyChanged()
        {
            var ledger = new ImportLedger(filePath: null);
            string a = WriteSource("a.fbx", "a");
            string b = WriteSource("b.fbx", "b");
            foreach (string s in new[] { a, b })
            {
                var e = new ImportLedgerEntry { Source = s };
                e.TryStamp();
                ledger.Record(e);
            }
            File.WriteAllText(b, "b2");
            Assert.Equal(new[] { ZenEditor.Core.PathHelper.Normalize(b) }, ledger.FindOutOfDate().Select(e => e.Source).ToArray());
        }

        [Fact]
        public void OptionsJson_RoundTrips_FbxOptions_And_ClonesIndependently()
        {
            var options = new FbxImportOptions { MetersPerUnit = 0.01, ImportTextures = false, CreateSubfolder = false };
            string? json = ImportOptionsJson.Serialize(options);
            Assert.NotNull(json);

            var restored = (FbxImportOptions)ImportOptionsJson.Deserialize(json, new FbxImportOptions())!;
            Assert.Equal(0.01, restored.MetersPerUnit);
            Assert.False(restored.ImportTextures);
            Assert.False(restored.CreateSubfolder);
            Assert.True(restored.ImportMaterials);

            var clone = (FbxImportOptions)ImportOptionsJson.Clone(options)!;
            clone.MetersPerUnit = 1.0;
            Assert.Equal(0.01, options.MetersPerUnit);

            // 壊れた JSON は template(既定)へフォールバック。
            var fallback = (FbxImportOptions)ImportOptionsJson.Deserialize("{not json", new FbxImportOptions())!;
            Assert.Equal(0.0, fallback.MetersPerUnit);

            // 既定へのリセット(CopyInto)は同一インスタンスを書き換える。
            ImportOptionsJson.CopyInto(new FbxImportOptions(), options);
            Assert.True(options.ImportTextures);
            Assert.Equal(0.0, options.MetersPerUnit);
        }
    }
}
