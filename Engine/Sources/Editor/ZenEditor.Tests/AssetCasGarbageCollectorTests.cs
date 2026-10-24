using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Text;
using Xunit;
using ZenEditor.Core.Assets;

namespace ZenEditor.Tests
{
    /// <summary>
    /// CAS の回収(AssetCasGarbageCollector): 参照されなくなった blob だけを消す。アセット・記録が指す実体(とそのチャンク)・
    /// 生きているプロセスのピン(C++ CasPins のジャーナル)・猶予より新しい blob は残す。終了したプロセスのピン記録は捨てる。
    /// </summary>
    public sealed class AssetCasGarbageCollectorTests : IDisposable
    {
        private readonly string _directory = Path.Combine(Path.GetTempPath(), "ZenCasGcTests", Guid.NewGuid().ToString("N"));
        private readonly string _cas;
        private static readonly DateTime Now = new(2026, 9, 29, 12, 0, 0, DateTimeKind.Utc);
        private static readonly TimeSpan Grace = TimeSpan.FromMinutes(10);

        public AssetCasGarbageCollectorTests()
        {
            _cas = Path.Combine(_directory, AssetCas.DirectoryName);
            Directory.CreateDirectory(Path.Combine(_cas, AssetCasGarbageCollector.PinDirectoryName));
        }

        public void Dispose()
        {
            try { Directory.Delete(_directory, recursive: true); } catch (IOException) { }
        }

        /// <summary>blob を置き、名前(HEX32)を返す。old = 猶予より古い更新時刻。</summary>
        private string Blob(string content, bool old = true)
        {
            ContentHash hash = AssetCas.Store(_directory, Encoding.UTF8.GetBytes(content));
            string path = Path.Combine(_cas, AssetCas.FileNameOf(hash));
            File.SetLastWriteTimeUtc(path, old ? Now - TimeSpan.FromHours(1) : Now - TimeSpan.FromMinutes(1));
            return Path.GetFileNameWithoutExtension(path);
        }

        private static ContentHash HashFromName(string name)
        {
            var full = new byte[ContentHash.Size];
            Convert.FromHexString(name).CopyTo(full, 0);
            return new ContentHash(full);
        }

        /// <summary>チャンクとして names を参照するアセットファイルを書く。</summary>
        private static void WriteAsset(string path, params string[] names)
        {
            var header = new AssetFileHeader { AssetId = AssetId.New(), AssetTypeId = new AssetTypeId(0x54455354), IsProduct = true };
            foreach (string name in names)
            {
                header.BulkChunks.Add(new BulkChunkRef { Kind = BulkChunkKind.ContentHash, RawSize = 1, Hash = HashFromName(name) });
            }
            using FileStream stream = File.Create(path);
            AssetFile.Write(stream, header, new byte[4]);
        }

        private bool Exists(string name) => File.Exists(Path.Combine(_cas, name + ".bin"));

        [Fact]
        public void Collect_DeletesOnlyUnreferencedUnpinnedOldBlobs()
        {
            string referenced = Blob("referenced");
            string orphan = Blob("orphan");
            string pinnedLive = Blob("pinned-live");
            string pinnedThenUnpinned = Blob("pinned-then-unpinned");
            string pinnedByDeadProcess = Blob("pinned-by-dead-process");
            string recent = Blob("recent", old: false);
            WriteAsset(Path.Combine(_directory, "Product.znasset"), referenced);

            // 記録(派生キャッシュ)が指す実体と、その実体のチャンク。
            string recordChunk = Blob("record-chunk");
            string productCopyPath = Path.Combine(_directory, "copy.tmp.znasset");
            WriteAsset(productCopyPath, recordChunk);
            string productHex = AssetCas.StoreFile(_directory, productCopyPath);
            File.Delete(productCopyPath);
            File.SetLastWriteTimeUtc(Path.Combine(_cas, productHex + ".bin"), Now - TimeSpan.FromHours(1));
            string record = Path.Combine(_directory, "record", "a.cookmanifest");
            Directory.CreateDirectory(Path.GetDirectoryName(record)!);
            CookManifest.Create("key", Array.Empty<CookSourceDependency>(), productHex, Array.Empty<string>()).SaveAtomic(record);

            // 生きているプロセスのピン(記録を削除拒否で開いたまま)と、終了したプロセスの残骸。
            string liveJournal = Path.Combine(_cas, AssetCasGarbageCollector.PinDirectoryName, "1234-live.pin");
            using var live = new FileStream(liveJournal, FileMode.Create, FileAccess.Write, FileShare.ReadWrite);
            byte[] liveText = Encoding.ASCII.GetBytes($"+{pinnedLive}\n+{pinnedThenUnpinned}\n-{pinnedThenUnpinned}\n");
            live.Write(liveText);
            live.Flush();
            string deadJournal = Path.Combine(_cas, AssetCasGarbageCollector.PinDirectoryName, "999-dead.pin");
            File.WriteAllText(deadJournal, $"+{pinnedByDeadProcess}\n");

            // 空予行: 何も消さない(数えるだけ)。
            AssetCasGarbageCollector.Result dry = AssetCasGarbageCollector.Collect(_directory, Grace, dryRun: true, new[] { record }, Now);
            Assert.Equal(3, dry.Deleted);
            Assert.True(Exists(orphan));
            Assert.True(File.Exists(deadJournal));

            AssetCasGarbageCollector.Result result = AssetCasGarbageCollector.Collect(_directory, Grace, dryRun: false, new[] { record }, Now);
            Assert.True(Exists(referenced), "アセットが参照する blob を消した");
            Assert.True(Exists(productHex), "記録が指す実体を消した");
            Assert.True(Exists(recordChunk), "記録が指す実体のチャンクを消した");
            Assert.True(Exists(pinnedLive), "生きているプロセスがピンしている blob を消した");
            Assert.True(Exists(recent), "猶予より新しい blob を消した");
            Assert.False(Exists(orphan));
            Assert.False(Exists(pinnedThenUnpinned), "ピンを外した blob が残った");
            Assert.False(Exists(pinnedByDeadProcess), "終了したプロセスのピンを生きているとみなした");
            Assert.Equal(new[] { orphan, pinnedThenUnpinned, pinnedByDeadProcess }.OrderBy(n => n), result.DeletedBlobs.OrderBy(n => n));
            Assert.Equal(1, result.LivePinJournals);
            Assert.Equal(1, result.StalePinsRemoved);
            Assert.False(File.Exists(deadJournal));
            Assert.True(File.Exists(liveJournal));
        }

        [Fact]
        public void StoreTouchesReusedBlobSoItFallsIntoGrace()
        {
            string name = Blob("reused"); // 猶予より古い孤児
            _ = AssetCas.Store(_directory, Encoding.UTF8.GetBytes("reused")); // 別の cook が同じ内容を再利用(公開前)
            AssetCasGarbageCollector.Result result = AssetCasGarbageCollector.Collect(
                _directory, Grace, dryRun: false, Array.Empty<string>(), DateTime.UtcNow);
            Assert.True(Exists(name), "再利用された直後の blob を回収した(公開前の cook を壊す)");
            Assert.Equal(1, result.KeptRecent);
        }
    }
}
