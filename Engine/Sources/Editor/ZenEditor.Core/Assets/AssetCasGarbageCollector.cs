using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// CAS(<see cref="AssetCas"/>)の回収。**参照されなくなった blob だけ**を消す。参照とみなすもの:
    /// <list type="bullet">
    ///   <item>同じディレクトリの Zen アセット(product / source)の ContentHash チャンク</item>
    ///   <item>記録(<c>.cookmanifest</c>: 同じディレクトリの記録と派生キャッシュの記録)が指す product 実体 <c>cas/&lt;ProductHash&gt;.bin</c>
    ///         と、その実体の ContentHash チャンク</item>
    ///   <item>生きているプロセスのピン(<c>cas/.pins/*.pin</c>。C++ <c>zen::CasPins</c> が書くジャーナル。使用中の旧世代・進行中の読み込み)</item>
    ///   <item>猶予時間より新しい blob(書いた直後で、まだ product が公開されていない cook の途中を守る。既存 blob の再利用は
    ///         書き手が更新時刻を進める = 猶予に入る)</item>
    /// </list>
    /// ピンの生存判定: 記録ファイルは持ち主のプロセスが削除拒否で開いたまま持つ。排他で開けない = 生きている(読む)、
    /// 開ける = 終了したプロセスの残骸(回収時に消す)。記録は <c>+HEX32</c> / <c>-HEX32</c> の行で、差し引き 1 以上がピン。
    /// 派生キャッシュの記録そのものの期限切れ(古い記録の削除)は扱わない(記録が残る限り実体も残る = 安全側)。
    /// </summary>
    public static class AssetCasGarbageCollector
    {
        public const string PinDirectoryName = ".pins";

        public sealed record Result(
            int Blobs, int Referenced, int Pinned, int KeptRecent, int Deleted, long DeletedBytes, int StalePinsRemoved,
            int LivePinJournals, IReadOnlyList<string> DeletedBlobs)
        {
            /// <summary>生きているプロセスの記録から読んだピンの数(参照もされている blob を含む。診断用)。</summary>
            public int PinsRead { get; init; }
        }

        /// <summary>
        /// <paramref name="assetDirectory"/>(product の置き場。その下の <c>cas/</c> が対象)を回収する。
        /// <paramref name="recordFiles"/> = 追加で参照を読む記録(既定 null = 派生キャッシュの記録を全部)。
        /// <paramref name="dryRun"/> = 消さずに数えるだけ(ピンの残骸も消さない)。
        /// </summary>
        public static Result Collect(string assetDirectory, TimeSpan grace, bool dryRun, IEnumerable<string>? recordFiles = null,
            DateTime? nowUtc = null)
        {
            string casDirectory = Path.Combine(assetDirectory, AssetCas.DirectoryName);
            if (!Directory.Exists(casDirectory))
            {
                return new Result(0, 0, 0, 0, 0, 0, 0, 0, Array.Empty<string>());
            }
            DateTime now = nowUtc ?? DateTime.UtcNow;

            // ① 参照(product / source のチャンク、記録が指す実体とそのチャンク)。
            var referenced = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
            foreach (string file in Directory.EnumerateFiles(assetDirectory))
            {
                if (file.EndsWith(CookManifest.Extension, StringComparison.OrdinalIgnoreCase))
                {
                    AddRecord(file, casDirectory, referenced);
                    continue;
                }
                AddChunkReferences(file, referenced);
            }
            IEnumerable<string> records = recordFiles ?? (Directory.Exists(DerivedDataCache.Root)
                ? Directory.EnumerateFiles(DerivedDataCache.Root, "*" + CookManifest.Extension, SearchOption.AllDirectories)
                : Enumerable.Empty<string>());
            foreach (string record in records)
            {
                AddRecord(record, casDirectory, referenced);
            }

            // ② ピン(生きているプロセスの記録だけ。残骸は消す)。
            var pinned = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
            int stalePins = 0;
            int livePins = 0;
            string pinDirectory = Path.Combine(casDirectory, PinDirectoryName);
            if (Directory.Exists(pinDirectory))
            {
                foreach (string journal in Directory.EnumerateFiles(pinDirectory, "*.pin"))
                {
                    if (IsLiveJournal(journal))
                    {
                        livePins++;
                        ReadPins(journal, pinned);
                        continue;
                    }
                    stalePins++;
                    if (!dryRun)
                    {
                        TryDelete(journal);
                    }
                }
            }

            // ③ 回収: 参照もピンも無く、猶予より古い blob。書きかけの一時ファイルも猶予より古ければ消す。
            int blobs = 0;
            int keptReferenced = 0;
            int keptPinned = 0;
            int keptRecent = 0;
            long deletedBytes = 0;
            var deleted = new List<string>();
            foreach (string blob in Directory.EnumerateFiles(casDirectory, "*.bin"))
            {
                blobs++;
                string name = Path.GetFileNameWithoutExtension(blob);
                if (referenced.Contains(name))
                {
                    keptReferenced++;
                    continue;
                }
                if (pinned.Contains(name))
                {
                    keptPinned++;
                    continue;
                }
                var info = new FileInfo(blob);
                if (now - info.LastWriteTimeUtc < grace)
                {
                    keptRecent++;
                    continue;
                }
                if (dryRun || TryDelete(blob))
                {
                    deletedBytes += info.Length;
                    deleted.Add(name);
                }
            }
            if (!dryRun)
            {
                foreach (string temp in Directory.EnumerateFiles(casDirectory, "*.tmp"))
                {
                    if (now - File.GetLastWriteTimeUtc(temp) >= grace)
                    {
                        TryDelete(temp);
                    }
                }
            }
            return new Result(blobs, keptReferenced, keptPinned, keptRecent, deleted.Count, deletedBytes, stalePins, livePins, deleted)
            {
                PinsRead = pinned.Count,
            };
        }

        private static void AddChunkReferences(string file, HashSet<string> referenced)
        {
            if (!AssetFile.TryReadHeader(file, out AssetFileHeader header))
            {
                return; // Zen アセットでない(記録・一時ファイル等)
            }
            foreach (BulkChunkRef chunk in header.BulkChunks)
            {
                if (chunk.Kind == BulkChunkKind.ContentHash)
                {
                    referenced.Add(Path.GetFileNameWithoutExtension(AssetCas.FileNameOf(chunk.Hash)));
                }
            }
        }

        private static void AddRecord(string recordFile, string casDirectory, HashSet<string> referenced)
        {
            CookManifest? manifest = CookManifest.TryLoad(recordFile);
            if (manifest == null || string.IsNullOrEmpty(manifest.ProductHash))
            {
                return;
            }
            string productBlob = Path.Combine(casDirectory, manifest.ProductHash.ToUpperInvariant() + ".bin");
            if (!File.Exists(productBlob))
            {
                return; // この記録の実体は別のディレクトリ(または product そのもの = 同じディレクトリの .znasset が参照を持つ)
            }
            referenced.Add(manifest.ProductHash.ToUpperInvariant());
            AddChunkReferences(productBlob, referenced); // 実体(product のコピー)が指すチャンクも生かす
        }

        /// <summary>持ち主が開いたまま = 排他で開けない = 生きている。</summary>
        private static bool IsLiveJournal(string journal)
        {
            try
            {
                using var probe = new FileStream(journal, FileMode.Open, FileAccess.Read, FileShare.None);
                return false;
            }
            catch (IOException)
            {
                return true;
            }
            catch (UnauthorizedAccessException)
            {
                return true;
            }
        }

        /// <summary>記録の差し引き(<c>+HEX</c> で +1、<c>-HEX</c> で −1)が 1 以上の blob 名を足す。</summary>
        internal static void ReadPins(string journal, HashSet<string> pinned)
        {
            string text;
            try
            {
                using var stream = new FileStream(journal, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete);
                using var reader = new StreamReader(stream);
                text = reader.ReadToEnd();
            }
            catch (IOException)
            {
                return;
            }
            var counts = new Dictionary<string, int>(StringComparer.OrdinalIgnoreCase);
            foreach (string line in text.Split('\n'))
            {
                if (line.Length < 2 || (line[0] != '+' && line[0] != '-'))
                {
                    continue; // 追記途中の最後の行(改行前)は次の回収で読む
                }
                string name = line[1..].Trim();
                counts[name] = counts.GetValueOrDefault(name) + (line[0] == '+' ? 1 : -1);
            }
            foreach (KeyValuePair<string, int> pair in counts)
            {
                if (pair.Value > 0)
                {
                    pinned.Add(pair.Key);
                }
            }
        }

        private static bool TryDelete(string path)
        {
            try
            {
                File.Delete(path);
                return true;
            }
            catch (Exception e) when (e is IOException or UnauthorizedAccessException)
            {
                return false; // 使用中(外部ツール等)= 次の回収で
            }
        }
    }
}
