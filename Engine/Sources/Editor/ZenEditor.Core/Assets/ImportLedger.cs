using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Text.Json;
using System.Text.Json.Serialization;

namespace ZenEditor.Core.Assets
{
    /// <summary>ソース 1 本ぶんの「どこへ・どの設定で・どの内容から」取り込んだかの記録。</summary>
    public sealed class ImportLedgerEntry
    {
        /// <summary>ソースの絶対パス(正規化済み。索引キー)。</summary>
        [JsonPropertyName("source")] public string Source { get; set; } = string.Empty;

        /// <summary>取り込み先(仮想フォルダ)。シーンは合成先フォルダ、単体アセットは配置フォルダ。</summary>
        [JsonPropertyName("targetFolder")] public string TargetFolder { get; set; } = string.Empty;

        /// <summary>単体アセット(in-process インポータ)の生成物(仮想パス)。シーンは空。</summary>
        [JsonPropertyName("primaryAsset")] public string PrimaryAsset { get; set; } = string.Empty;

        /// <summary>シーン(外部ツール=1 ソース→多アセット)か。再インポート経路の分岐に使う。</summary>
        [JsonPropertyName("isScene")] public bool IsScene { get; set; }

        /// <summary>使用したインポート設定(<see cref="ImportOptionsJson"/>)。null = 設定なし。</summary>
        [JsonPropertyName("options")] public string? OptionsJson { get; set; }

        [JsonPropertyName("sourceSize")] public long SourceSize { get; set; }
        [JsonPropertyName("sourceModifiedUtc")] public DateTime SourceModifiedUtc { get; set; }
        [JsonPropertyName("sourceHash")] public string SourceHash { get; set; } = string.Empty;
        [JsonPropertyName("importedAtUtc")] public DateTime ImportedAtUtc { get; set; }

        /// <summary>現在のファイルでスタンプ(size/mtime/hash)を取り直す。ファイルが無ければ false。</summary>
        public bool TryStamp()
        {
            var info = new FileInfo(Source);
            if (!info.Exists)
            {
                return false;
            }
            try
            {
                SourceHash = AssetHash.OfFileHex(Source);
            }
            catch (IOException)
            {
                return false;
            }
            SourceSize = info.Length;
            SourceModifiedUtc = info.LastWriteTimeUtc;
            return true;
        }

        /// <summary>
        /// ソースが記録時から変わっているか。size/mtime で安価に足切りし、変わって見えるときだけハッシュで確定する
        /// (SVN の update は mtime を書き換えるが内容が同じこともある = 誤警報を出さない)。欠落は「変更なし」扱い
        /// (再リンクは別の問題)。
        /// </summary>
        public bool IsOutOfDate()
        {
            var info = new FileInfo(Source);
            if (!info.Exists)
            {
                return false;
            }
            if (info.Length == SourceSize && info.LastWriteTimeUtc == SourceModifiedUtc)
            {
                return false;
            }
            if (string.IsNullOrEmpty(SourceHash))
            {
                return true; // ハッシュ未記録(旧記録)= mtime 差で判断
            }
            try
            {
                return !string.Equals(AssetHash.OfFileHex(Source), SourceHash, StringComparison.OrdinalIgnoreCase);
            }
            catch (IOException)
            {
                return false; // 書き込み中(SVN 展開途中)は次回に回す
            }
        }
    }

    /// <summary>
    /// インポート台帳: ソース → (取り込み先・設定・内容スタンプ)。エディタ/CLI が共有する<b>唯一の再インポート根拠</b>。
    /// 用途: (1) 再インポートを「同じ設定・同じ場所」で再現する、(2) ソースの外部更新(SVN 等)を検知して
    /// 再インポートを提案する。.znasset へ埋めない理由: シーンは 1 ソース→多アセットで、生成物(メッシュ等)は
    /// C# composer が組むため単一ファイルに帰属させられない。
    /// </summary>
    public interface IImportLedger
    {
        IReadOnlyCollection<ImportLedgerEntry> Entries { get; }

        bool TryGet(string sourceAbsolutePath, out ImportLedgerEntry entry);

        /// <summary>記録(同一ソースは上書き)。永続化まで行う。</summary>
        void Record(ImportLedgerEntry entry);

        void Remove(string sourceAbsolutePath);

        /// <summary>ソースが記録時から変わっている記録(ハッシュ確定済み)。I/O を伴うので UI スレッドで呼ばない。</summary>
        IReadOnlyList<ImportLedgerEntry> FindOutOfDate();

        /// <summary>記録の変化(Record/Remove)。任意スレッドから発火し得る。</summary>
        event Action? Changed;
    }

    public sealed class ImportLedger : IImportLedger
    {
        private readonly string? _filePath; // null = メモリのみ(テスト)
        private readonly object _gate = new();
        private readonly Dictionary<string, ImportLedgerEntry> _bySource = new(StringComparer.OrdinalIgnoreCase);

        public event Action? Changed;

        public ImportLedger(string? filePath)
        {
            _filePath = filePath;
            Load();
        }

        public IReadOnlyCollection<ImportLedgerEntry> Entries
        {
            get { lock (_gate) { return _bySource.Values.ToList(); } }
        }

        public bool TryGet(string sourceAbsolutePath, out ImportLedgerEntry entry)
        {
            lock (_gate)
            {
                return _bySource.TryGetValue(PathHelper.Normalize(sourceAbsolutePath), out entry!);
            }
        }

        public void Record(ImportLedgerEntry entry)
        {
            if (string.IsNullOrEmpty(entry.Source))
            {
                return;
            }
            entry.Source = PathHelper.Normalize(entry.Source);
            lock (_gate)
            {
                _bySource[entry.Source] = entry;
                Save();
            }
            Changed?.Invoke();
        }

        public void Remove(string sourceAbsolutePath)
        {
            bool removed;
            lock (_gate)
            {
                removed = _bySource.Remove(PathHelper.Normalize(sourceAbsolutePath));
                if (removed)
                {
                    Save();
                }
            }
            if (removed)
            {
                Changed?.Invoke();
            }
        }

        public IReadOnlyList<ImportLedgerEntry> FindOutOfDate() =>
            Entries.Where(e => e.IsOutOfDate()).OrderBy(e => e.Source, StringComparer.OrdinalIgnoreCase).ToList();

        private void Load()
        {
            if (_filePath == null || !File.Exists(_filePath))
            {
                return;
            }
            try
            {
                List<ImportLedgerEntry>? entries =
                    JsonSerializer.Deserialize<List<ImportLedgerEntry>>(File.ReadAllText(_filePath));
                foreach (ImportLedgerEntry e in entries ?? new List<ImportLedgerEntry>())
                {
                    if (!string.IsNullOrEmpty(e.Source))
                    {
                        _bySource[PathHelper.Normalize(e.Source)] = e;
                    }
                }
            }
            catch (Exception ex) when (ex is IOException or JsonException)
            {
                // 壊れた台帳は空から始める(インポート自体は妨げない)。
            }
        }

        private void Save()
        {
            if (_filePath == null)
            {
                return;
            }
            try
            {
                Directory.CreateDirectory(Path.GetDirectoryName(_filePath)!);
                string json = JsonSerializer.Serialize(
                    _bySource.Values.OrderBy(e => e.Source, StringComparer.OrdinalIgnoreCase).ToList(),
                    new JsonSerializerOptions { WriteIndented = true });
                File.WriteAllText(_filePath, json);
            }
            catch (IOException)
            {
                // best-effort(次回の Record で再試行される)
            }
        }
    }
}
