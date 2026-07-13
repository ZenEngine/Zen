using System;
using System.Collections.Generic;
using System.Linq;
using System.Threading.Tasks;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// ある時点のアセット参照グラフ(不変スナップショット)。リファレンスビューアが読む。
    /// 依存(このアセットが参照する)と被参照(このアセットを参照する)の両方向を id で引ける。
    /// </summary>
    public sealed class AssetReferenceSnapshot
    {
        private static readonly IReadOnlyList<AssetId> None = Array.Empty<AssetId>();
        private readonly IReadOnlyDictionary<AssetId, IReadOnlyList<AssetId>> _dependencies;
        private readonly IReadOnlyDictionary<AssetId, IReadOnlyList<AssetId>> _referencers;

        /// <summary>索引時点のアセットメタ(名前/型の表示解決用)。索引に無い参照先は「Missing」。</summary>
        public IReadOnlyDictionary<AssetId, AssetRecord> Records { get; }

        public AssetReferenceSnapshot(
            IReadOnlyDictionary<AssetId, AssetRecord> records,
            IReadOnlyDictionary<AssetId, IReadOnlyList<AssetId>> dependencies,
            IReadOnlyDictionary<AssetId, IReadOnlyList<AssetId>> referencers)
        {
            Records = records;
            _dependencies = dependencies;
            _referencers = referencers;
        }

        /// <summary>このアセットが参照しているアセット(出次数)。</summary>
        public IReadOnlyList<AssetId> GetDependencies(AssetId id) =>
            _dependencies.TryGetValue(id, out IReadOnlyList<AssetId>? deps) ? deps : None;

        /// <summary>このアセットを参照しているアセット(入次数)。</summary>
        public IReadOnlyList<AssetId> GetReferencers(AssetId id) =>
            _referencers.TryGetValue(id, out IReadOnlyList<AssetId>? refs) ? refs : None;
    }

    /// <summary>
    /// 全 .znasset のペイロードを <see cref="AssetReferenceScanner"/> で走査して参照グラフを作る。
    /// デシリアライズ無し(ヘッダ+ペイロード読み+タグ歩き)なので全走査でも軽い。スナップショット方式
    /// (開くたび/Refresh で作り直し)にして、増分無効化の複雑さを持たない。
    /// </summary>
    public sealed class AssetReferenceService
    {
        private readonly IAssetRegistry _registry;
        private readonly IContentMount _mount;

        public AssetReferenceService(IAssetRegistry registry, IContentMount mount)
        {
            _registry = registry;
            _mount = mount;
        }

        /// <summary>
        /// 参照グラフを構築する。索引の列挙(UI スレッド前提)だけ同期で行い、ファイル走査は背景へ。
        /// </summary>
        public async Task<AssetReferenceSnapshot> BuildSnapshotAsync()
        {
            // ContentDatabase.Enumerate は UI スレッド前提(非ロック読み)なので、ここで実体化してから背景へ。
            var targets = new List<(AssetRecord Record, string RealPath)>();
            var records = new Dictionary<AssetId, AssetRecord>();
            foreach (AssetRecord record in _registry.Enumerate())
            {
                // .cs 等の「id を持たない索引項目」は対象外。
                if (!record.AssetId.IsValid
                    || !record.Path.EndsWith(AssetFile.Extension, StringComparison.OrdinalIgnoreCase))
                {
                    continue;
                }
                records[record.AssetId] = record;
                if (_mount.TryResolve(record.Path, out string real) && !string.IsNullOrEmpty(real))
                {
                    targets.Add((record, real));
                }
            }

            return await Task.Run(() =>
            {
                var dependencies = new Dictionary<AssetId, IReadOnlyList<AssetId>>(targets.Count);
                foreach ((AssetRecord record, string real) in targets)
                {
                    HashSet<AssetId> found = ScanFile(real);
                    found.Remove(record.AssetId); // 自己参照(自 id の混入)は依存に数えない
                    if (found.Count > 0)
                    {
                        dependencies[record.AssetId] = found.ToArray();
                    }
                }

                // 逆引き(被参照)はここで一度だけ転置する。
                var referencers = new Dictionary<AssetId, List<AssetId>>();
                foreach ((AssetId source, IReadOnlyList<AssetId> deps) in dependencies)
                {
                    foreach (AssetId target in deps)
                    {
                        if (!referencers.TryGetValue(target, out List<AssetId>? list))
                        {
                            referencers[target] = list = new List<AssetId>();
                        }
                        list.Add(source);
                    }
                }
                return new AssetReferenceSnapshot(
                    records,
                    dependencies,
                    referencers.ToDictionary(kv => kv.Key, kv => (IReadOnlyList<AssetId>)kv.Value.ToArray()));
            });
        }

        private static HashSet<AssetId> ScanFile(string realPath)
        {
            try
            {
                if (!AssetFile.TryReadHeader(realPath, out AssetFileHeader header))
                {
                    return new HashSet<AssetId>();
                }
                byte[] payload = AssetFile.ReadPayload(realPath, header);
                return AssetReferenceScanner.ScanPayload(payload);
            }
            catch (Exception)
            {
                // 読み取り中の書き込み衝突・削除等。1 ファイル分を欠いてもビューア全体は成立する。
                return new HashSet<AssetId>();
            }
        }
    }
}
