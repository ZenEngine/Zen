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
    /// 参照グラフの読み口(リファレンスビューア用)。実体は <see cref="AssetIndexService"/>(AssetSystemV2 §8)
    /// — 依存/逆参照は**索引だけ**から作り、payload は開かない(P11。payload を読むのは索引の更新時のみ)。
    /// </summary>
    public sealed class AssetReferenceService
    {
        private readonly AssetIndexService _index;

        public AssetReferenceService(AssetIndexService index)
        {
            _index = index;
        }

        /// <summary>参照グラフを構築する(索引の差分更新 → Links の転置のみ。全 payload 走査はしない)。</summary>
        public async Task<AssetReferenceSnapshot> BuildSnapshotAsync()
        {
            IReadOnlyList<AssetIndexService.Entry> entries = await _index.RefreshAsync();

            var records = new Dictionary<AssetId, AssetRecord>(entries.Count);
            var dependencies = new Dictionary<AssetId, IReadOnlyList<AssetId>>(entries.Count);
            var referencers = new Dictionary<AssetId, List<AssetId>>();
            foreach (AssetIndexService.Entry entry in entries)
            {
                records[entry.Id] = new AssetRecord(entry.Path, entry.Id, new AssetTypeId(entry.TypeId));
                if (entry.Links.Count > 0)
                {
                    dependencies[entry.Id] = entry.Links.ToArray();
                    foreach (AssetId target in entry.Links)
                    {
                        if (!referencers.TryGetValue(target, out List<AssetId>? list))
                        {
                            referencers[target] = list = new List<AssetId>();
                        }
                        list.Add(entry.Id);
                    }
                }
            }
            return new AssetReferenceSnapshot(
                records,
                dependencies,
                referencers.ToDictionary(kv => kv.Key, kv => (IReadOnlyList<AssetId>)kv.Value.ToArray()));
        }
    }
}
