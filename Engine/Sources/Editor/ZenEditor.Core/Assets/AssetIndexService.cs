using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Text.Json;
using System.Threading.Tasks;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// Asset Index(AssetSystemV2 §8。[Marcelis] の Asset Indexer を実装指針に)。
    ///
    /// **索引するのは Type / GUID / Name / Links(参照)だけ**(プロパティ全量は索引しない)。
    /// ブラウズ/依存グラフ/逆参照/validation は索引だけを読む — payload を開くのは**索引の更新時**のみ
    /// (P11)。エントリはファイル層(1 .znasset = 1 行)。オブジェクト層(SubId)は ExportMap が
    /// 複数行になる型(将来)で拡張する。
    ///
    /// 更新経路:
    /// - 初回/修復 = フルスキャン(stat 比較で不変ファイルは読み直さない)
    /// - 以後 = エディタの保存/インポートイベント駆動(<see cref="NotifyAssetChanged"/>)。
    ///   USN Journal 差分は将来(スキーマと経路はこの形のまま置き換えられる)
    /// - ディスク永続(Intermediate/AssetIndex.json)= エディタ再起動を跨いで stat 一致分の再読を省く
    ///
    /// Links の抽出は現状 ImportMap ∪ payload タグ走査(コンポーネント参照が ZTBS blob 内にある間の橋。
    /// N5 の record ZTFS 化が済めば ImportMap のみ=payload 非依存に縮退する)。
    /// </summary>
    public sealed class AssetIndexService
    {
        private const int FormatVersion = 1;

        public sealed class Entry
        {
            public AssetId Id { get; set; }
            public uint TypeId { get; set; }
            public string Name { get; set; } = string.Empty;   // RegistryMeta(payload を開かないブラウズ名)
            public string Path { get; set; } = string.Empty;   // 仮想パス(表示/解決用。identity ではない)
            public List<AssetId> Links { get; set; } = new();  // 参照(Hard/Soft 区別なしの出次数)
            public long FileSize { get; set; }
            public long FileTimeUtcTicks { get; set; }
        }

        private readonly IAssetRegistry _registry;
        private readonly IContentMount _mount;
        private readonly Dictionary<AssetId, Entry> _entries = new();
        private readonly object _gate = new();
        private bool _loadedFromDisk;

        public AssetIndexService(IAssetRegistry registry, IContentMount mount, IAssetManager? manager = null)
        {
            _registry = registry;
            _mount = mount;
            // 保存イベント駆動の増分更新(§8。イベント+将来 USN)。manager 無し=ヘッドレスでは stat 差分のみ。
            if (manager != null)
            {
                manager.Saved += id =>
                {
                    if (_registry.TryGetAsset(id, out AssetRecord record))
                    {
                        NotifyAssetChanged(id, record.Path);
                    }
                };
            }
        }

        private static string CacheFilePath => System.IO.Path.Combine(EditorPaths.IntermediateDir, "AssetIndex.json");

        /// <summary>
        /// 索引を最新化して全エントリを返す(初回はディスクキャッシュ読み+差分スキャン)。
        /// UI スレッドで索引列挙 → ファイル IO は背景スレッド。
        /// </summary>
        public async Task<IReadOnlyList<Entry>> RefreshAsync()
        {
            // ContentDatabase.Enumerate は UI スレッド前提。ここで実体化してから背景へ。
            var targets = new List<(AssetRecord Record, string RealPath)>();
            foreach (AssetRecord record in _registry.Enumerate())
            {
                if (!record.AssetId.IsValid
                    || !record.Path.EndsWith(AssetFile.Extension, StringComparison.OrdinalIgnoreCase))
                {
                    continue;
                }
                if (_mount.TryResolve(record.Path, out string real) && !string.IsNullOrEmpty(real))
                {
                    targets.Add((record, real));
                }
            }

            return await Task.Run(() =>
            {
                lock (_gate)
                {
                    if (!_loadedFromDisk)
                    {
                        LoadCache();
                        _loadedFromDisk = true;
                    }

                    var seen = new HashSet<AssetId>();
                    bool dirty = false;
                    foreach ((AssetRecord record, string real) in targets)
                    {
                        seen.Add(record.AssetId);
                        dirty |= UpdateEntryIfStale(record, real);
                    }
                    // 消えたファイルの行を落とす(索引は派生物=常に再構築可能)。
                    int removed = _entries.Keys.Where(id => !seen.Contains(id)).ToList()
                        .Sum(id => _entries.Remove(id) ? 1 : 0);
                    if (dirty || removed > 0)
                    {
                        SaveCache();
                    }
                    return (IReadOnlyList<Entry>)_entries.Values.Select(CloneEntry).ToList();
                }
            });
        }

        /// <summary>保存/インポート直後のイベント駆動更新(1 ファイル)。UI/背景どちらから呼んでもよい。</summary>
        public void NotifyAssetChanged(AssetId id, string virtualPath)
        {
            if (!id.IsValid || !_mount.TryResolve(virtualPath, out string real) || string.IsNullOrEmpty(real))
            {
                return;
            }
            lock (_gate)
            {
                if (UpdateEntryIfStale(new AssetRecord(virtualPath, id, AssetTypeId.None), real))
                {
                    SaveCache();
                }
            }
        }

        /// <summary>索引からの名前引き(payload を開かない)。無ければ空。</summary>
        public string NameOf(AssetId id)
        {
            lock (_gate)
            {
                return _entries.TryGetValue(id, out Entry? entry) ? entry.Name : string.Empty;
            }
        }

        /// <summary>validation: 索引に存在しない参照先(dangling)を列挙する。索引だけで完結する。</summary>
        public IReadOnlyList<(AssetId Source, AssetId Missing)> FindDanglingLinks()
        {
            lock (_gate)
            {
                var dangling = new List<(AssetId, AssetId)>();
                foreach (Entry entry in _entries.Values)
                {
                    foreach (AssetId link in entry.Links)
                    {
                        if (!_entries.ContainsKey(link))
                        {
                            dangling.Add((entry.Id, link));
                        }
                    }
                }
                return dangling;
            }
        }

        //--- 更新 --------------------------------------------------------------------------------

        /** stat(サイズ+更新時刻)が索引と一致すれば読み直さない。変化時のみ header+payload を読む。 */
        private bool UpdateEntryIfStale(AssetRecord record, string realPath)
        {
            long size;
            long timeTicks;
            try
            {
                var info = new FileInfo(realPath);
                size = info.Length;
                timeTicks = info.LastWriteTimeUtc.Ticks;
            }
            catch (IOException)
            {
                return false;
            }

            if (_entries.TryGetValue(record.AssetId, out Entry? existing)
                && existing.FileSize == size && existing.FileTimeUtcTicks == timeTicks
                && existing.Path == record.Path)
            {
                return false; // 不変(索引が真実のまま)
            }

            Entry entry = BuildEntry(record, realPath, size, timeTicks);
            _entries[record.AssetId] = entry;
            return true;
        }

        /** 1 ファイルの索引行を作る(ここだけが payload を開く)。 */
        private static Entry BuildEntry(AssetRecord record, string realPath, long size, long timeTicks)
        {
            var entry = new Entry
            {
                Id = record.AssetId,
                TypeId = record.TypeId.Value, // Entry は JSON キャッシュの DTO(wire u32)
                Path = record.Path,
                FileSize = size,
                FileTimeUtcTicks = timeTicks,
            };
            try
            {
                if (!AssetFile.TryReadHeader(realPath, out AssetFileHeader header))
                {
                    return entry;
                }
                entry.TypeId = header.AssetTypeId.Value;

                // 名前 = RegistryMeta(無い/壊れは空。ブラウズはパス名へフォールバック)。
                if (header.RegistryMeta is { Length: > 0 } meta)
                {
                    try { entry.Name = AssetRegistryMeta.Parse(meta).Name; }
                    catch (Exception e) when (e is InvalidDataException or NotSupportedException) { }
                }

                // Links = ImportMap ∪ payload タグ走査(ZTBS blob 内のコンポーネント参照を拾う橋)。
                var links = new HashSet<AssetId>(header.Imports.Select(i => i.Id));
                if (AssetFile.PayloadLooksTagged(realPath, header))
                {
                    byte[] payload = AssetFile.ReadPayload(realPath, header);
                    links.UnionWith(AssetReferenceScanner.ScanPayload(payload));
                }
                links.Remove(record.AssetId); // 自己参照は数えない
                links.Remove(AssetId.Empty);
                entry.Links = links.ToList();
            }
            catch (Exception)
            {
                // 読み取り中の書き込み衝突・削除等。stat が変わるので次回 Refresh で再試行される。
            }
            return entry;
        }

        private static Entry CloneEntry(Entry entry) => new()
        {
            Id = entry.Id,
            TypeId = entry.TypeId,
            Name = entry.Name,
            Path = entry.Path,
            Links = entry.Links.ToList(),
            FileSize = entry.FileSize,
            FileTimeUtcTicks = entry.FileTimeUtcTicks,
        };

        //--- 永続化(派生物=壊れていたら捨てて再構築)-----------------------------------------

        private sealed class CacheFile
        {
            public int Version { get; set; }
            public List<CacheEntry> Entries { get; set; } = new();
        }

        private sealed class CacheEntry
        {
            public ulong IdLow { get; set; }
            public ulong IdHigh { get; set; }
            public uint TypeId { get; set; }
            public string Name { get; set; } = string.Empty;
            public string Path { get; set; } = string.Empty;
            public List<ulong[]> Links { get; set; } = new();
            public long FileSize { get; set; }
            public long FileTimeUtcTicks { get; set; }
        }

        private void LoadCache()
        {
            try
            {
                if (!File.Exists(CacheFilePath))
                {
                    return;
                }
                var cache = JsonSerializer.Deserialize<CacheFile>(File.ReadAllText(CacheFilePath));
                if (cache is not { Version: FormatVersion })
                {
                    return;
                }
                foreach (CacheEntry cached in cache.Entries)
                {
                    var id = new AssetId(cached.IdLow, cached.IdHigh);
                    _entries[id] = new Entry
                    {
                        Id = id,
                        TypeId = cached.TypeId,
                        Name = cached.Name,
                        Path = cached.Path,
                        Links = cached.Links.Where(l => l.Length == 2).Select(l => new AssetId(l[0], l[1])).ToList(),
                        FileSize = cached.FileSize,
                        FileTimeUtcTicks = cached.FileTimeUtcTicks,
                    };
                }
            }
            catch (Exception e) when (e is IOException or JsonException)
            {
                _entries.Clear(); // 壊れたキャッシュは捨てる(次のフルスキャンで再構築)
            }
        }

        private void SaveCache()
        {
            try
            {
                var cache = new CacheFile
                {
                    Version = FormatVersion,
                    Entries = _entries.Values.Select(e => new CacheEntry
                    {
                        IdLow = e.Id.Low,
                        IdHigh = e.Id.High,
                        TypeId = e.TypeId,
                        Name = e.Name,
                        Path = e.Path,
                        Links = e.Links.Select(l => new[] { l.Low, l.High }).ToList(),
                        FileSize = e.FileSize,
                        FileTimeUtcTicks = e.FileTimeUtcTicks,
                    }).ToList(),
                };
                Directory.CreateDirectory(System.IO.Path.GetDirectoryName(CacheFilePath)!);
                File.WriteAllText(CacheFilePath, JsonSerializer.Serialize(cache));
            }
            catch (IOException)
            {
                // 索引は派生物。書けなくても次回再構築できる。
            }
        }
    }
}
