using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// ソース(FBX/PNG 等)の外部更新検知の「見張る対象と基準」を決める。
    /// 対象 = 台帳(<see cref="IImportLedger"/>)のソース ∪ 索引(<see cref="IAssetRegistry"/>)で封筒に取り込み記録を持つ
    /// アセットのソース。基準(どの内容から作られたか)は、封筒の記録(共有の真実。別マシンの再インポートも VCS で届く)と
    /// 台帳の記録(ローカル。Ignore や直近の再インポート)の<b>新しいほう</b>。封筒が新しければ台帳をそれで更新する
    /// (台帳 = 封筒のキャッシュ)。どちらにもスタンプが無い旧アセットは「今の内容が基準」として台帳に黙って記録する
    /// (VCS 管理下の .znasset を書き換えない・次に変わったときから検知が効く)。
    /// I/O(封筒ヘッダ読み/ハッシュ)を伴うので UI スレッドで呼ばない。
    /// </summary>
    public sealed class ImportSourceTracker
    {
        private readonly IImportLedger _ledger;
        private readonly IAssetRegistry _registry;
        private readonly IContentMount _mount;
        private readonly ISourceRootRegistry _roots;
        private readonly Func<string, bool> _isSceneSource;
        private readonly Func<string, AssetImportInfo?> _readInfo;

        // 封筒の記録は .znasset のサイズ/mtime が変わるまで再読みしない(アクティブ化のたびに全ヘッダを読まない)。
        private readonly Dictionary<string, (long Size, DateTime Mtime, AssetImportInfo? Info)> _infoByAssetPath =
            new(StringComparer.Ordinal);

        public ImportSourceTracker(
            IImportLedger ledger, IAssetRegistry registry, IContentMount mount, ISourceRootRegistry roots,
            Func<string, bool> isSceneSource, Func<string, AssetImportInfo?>? readInfo = null)
        {
            _ledger = ledger;
            _registry = registry;
            _mount = mount;
            _roots = roots;
            _isSceneSource = isSceneSource;
            _readInfo = readInfo ?? ReadInfoFromEnvelope;
        }

        /// <summary>見張るべきソースの絶対パス(監視ディレクトリの算出用)。I/O なし。</summary>
        public IReadOnlyCollection<string> KnownSources()
        {
            var sources = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
            foreach (ImportLedgerEntry e in _ledger.Entries)
            {
                sources.Add(PathHelper.Normalize(e.Source));
            }
            foreach (ImportedAssetRecord r in _registry.EnumerateImported())
            {
                if (_roots.TryResolvePortable(r.Source, out string abs))
                {
                    sources.Add(PathHelper.Normalize(abs));
                }
            }
            return sources;
        }

        public bool IsKnownSource(string sourceAbsolutePath)
        {
            if (_ledger.TryGet(sourceAbsolutePath, out _))
            {
                return true;
            }
            string norm = PathHelper.Normalize(sourceAbsolutePath);
            return _registry.EnumerateImported().Any(r =>
                _roots.TryResolvePortable(r.Source, out string abs)
                && string.Equals(PathHelper.Normalize(abs), norm, StringComparison.OrdinalIgnoreCase));
        }

        /// <summary>
        /// ソースごとに有効な基準(台帳エントリの形)を確定して返す。副作用: 台帳を封筒の新しい記録/旧アセットの初期基準で更新。
        /// 返る一覧は「記録時から変わったか」未判定(呼び出し側が <see cref="ImportLedgerEntry.IsOutOfDate"/> で確定する)。
        /// </summary>
        public IReadOnlyList<ImportLedgerEntry> Gather()
        {
            var assetsBySource = new Dictionary<string, List<(ImportedAssetRecord Record, AssetImportInfo? Info)>>(
                StringComparer.OrdinalIgnoreCase);
            foreach (ImportedAssetRecord record in _registry.EnumerateImported())
            {
                if (!_roots.TryResolvePortable(record.Source, out string abs))
                {
                    continue; // ルート未設定(root:// のマップ無し等)= このマシンでは見張れない
                }
                string key = PathHelper.Normalize(abs);
                if (!assetsBySource.TryGetValue(key, out List<(ImportedAssetRecord, AssetImportInfo?)>? list))
                {
                    assetsBySource[key] = list = new List<(ImportedAssetRecord, AssetImportInfo?)>();
                }
                list.Add((record, ReadInfoCached(record.Path)));
            }

            var result = new List<ImportLedgerEntry>();
            var seen = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
            foreach ((string source, List<(ImportedAssetRecord Record, AssetImportInfo? Info)> assets) in assetsBySource)
            {
                seen.Add(source);
                ImportLedgerEntry? local = _ledger.TryGet(source, out ImportLedgerEntry found) ? found : null;
                (ImportedAssetRecord Record, AssetImportInfo Info)? newest = null;
                foreach ((ImportedAssetRecord record, AssetImportInfo? info) in assets)
                {
                    if (info is { HasStamp: true } && (newest == null || info.ImportedAtUtc > newest.Value.Info.ImportedAtUtc))
                    {
                        newest = (record, info);
                    }
                }

                if (newest != null && (local == null || newest.Value.Info.ImportedAtUtc > local.ImportedAtUtc))
                {
                    // 封筒の記録が真実(別マシンで再インポートされた等)→ 台帳をそれで更新。
                    bool isScene = _isSceneSource(source);
                    ImportLedgerEntry entry = newest.Value.Info.ToLedgerEntry(
                        source, ShallowestFolder(assets.Select(a => a.Record.Path)), isScene, newest.Value.Record.Path);
                    _ledger.Record(entry);
                    result.Add(entry);
                }
                else if (local != null)
                {
                    result.Add(local);
                }
                else
                {
                    // 旧記録(スタンプなし)だけ = 基準が無い。今の内容を基準として台帳に記録し、次の変更から検知する。
                    bool isScene = _isSceneSource(source);
                    var entry = new ImportLedgerEntry
                    {
                        Source = source,
                        TargetFolder = ShallowestFolder(assets.Select(a => a.Record.Path)),
                        PrimaryAsset = isScene ? string.Empty : assets[0].Record.Path,
                        IsScene = isScene,
                        OptionsJson = assets.Select(a => a.Info?.OptionsJson).FirstOrDefault(j => j != null),
                        ImportedAtUtc = DateTime.UtcNow,
                    };
                    if (entry.TryStamp())
                    {
                        _ledger.Record(entry);
                    }
                    // 基準を今作ったばかりなので今回の候補には入れない(変化していない)。
                }
            }
            foreach (ImportLedgerEntry entry in _ledger.Entries)
            {
                if (seen.Add(entry.Source))
                {
                    result.Add(entry); // 台帳だけが知るソース(索引未反映/生成物が索引外)
                }
            }
            return result;
        }

        private AssetImportInfo? ReadInfoCached(string assetVirtualPath)
        {
            if (!_mount.TryResolve(assetVirtualPath, out string real) || string.IsNullOrEmpty(real))
            {
                return null;
            }
            var file = new FileInfo(real);
            if (!file.Exists)
            {
                return null;
            }
            if (_infoByAssetPath.TryGetValue(assetVirtualPath, out (long Size, DateTime Mtime, AssetImportInfo? Info) cached)
                && cached.Size == file.Length && cached.Mtime == file.LastWriteTimeUtc)
            {
                return cached.Info;
            }
            AssetImportInfo? info = _readInfo(real);
            _infoByAssetPath[assetVirtualPath] = (file.Length, file.LastWriteTimeUtc, info);
            return info;
        }

        private static AssetImportInfo? ReadInfoFromEnvelope(string realPath) =>
            AssetFile.TryReadHeader(realPath, out AssetFileHeader header) ? AssetImportInfo.TryParse(header.EditorMetadata) : null;

        /// <summary>シーン由来アセット群の取り込み先 = いちばん浅い親フォルダ(サブフォルダに散った Textures 等より上)。</summary>
        private static string ShallowestFolder(IEnumerable<string> assetVirtualPaths)
        {
            string? best = null;
            foreach (string path in assetVirtualPaths)
            {
                int slash = path.LastIndexOf('/');
                string folder = slash > 0 ? path[..slash] : path;
                if (best == null || folder.Count(c => c == '/') < best.Count(c => c == '/'))
                {
                    best = folder;
                }
            }
            return best ?? string.Empty;
        }
    }
}
