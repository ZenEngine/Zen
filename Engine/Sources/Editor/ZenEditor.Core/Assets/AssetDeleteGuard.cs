using System;
using System.Collections.Generic;
using System.Linq;
using System.Threading.Tasks;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// 削除ガード: 削除しようとしているアセット(フォルダは配下ごと)への<b>被参照</b>を索引から問い合わせる。
    /// 参照が残っていれば呼び出し側(コンテンツブラウザ)が確認ダイアログを出し、OK のときだけ強行する
    /// (警告付き強行 = 参照は壊れたまま残り、リファレンスビューアで Missing として見える)。
    /// 判定は <see cref="AssetReferenceService"/> のスナップショット(索引のみ・payload は開かない)。
    /// </summary>
    public sealed class AssetDeleteGuard
    {
        private readonly AssetReferenceService _references;

        public AssetDeleteGuard(AssetReferenceService references) => _references = references;

        /// <summary>被参照の問い合わせ結果(参照元は表示用にパスへ解決済み・名前順)。</summary>
        public sealed class Result
        {
            public static readonly Result None = new(Array.Empty<AssetRecord>(), Array.Empty<AssetRecord>());

            public Result(IReadOnlyList<AssetRecord> referencers, IReadOnlyList<AssetRecord> targets)
            {
                Referencers = referencers;
                Targets = targets;
                ReferencerPaths = referencers.Select(r => r.Path).ToArray();
            }

            /// <summary>削除対象の<b>外</b>から参照しているアセット(対象同士の相互参照は数えない)。名前順。</summary>
            public IReadOnlyList<AssetRecord> Referencers { get; }

            /// <summary>削除対象(フォルダは配下のアセットへ展開済み)のうち索引に載っているもの。</summary>
            public IReadOnlyList<AssetRecord> Targets { get; }

            /// <summary><see cref="Referencers"/> のパス(表示用)。</summary>
            public IReadOnlyList<string> ReferencerPaths { get; }

            public bool HasReferences => Referencers.Count > 0;
        }

        /// <summary>
        /// 削除対象(アセット id 群 + フォルダ仮想パス群)への被参照を集める。
        /// フォルダは索引上のパス前置き一致で配下アセットへ展開する。削除対象同士の参照は「壊れない」ので除外。
        /// </summary>
        public async Task<Result> CheckAsync(
            IReadOnlyCollection<AssetId> assets, IReadOnlyCollection<string> folders)
        {
            if (assets.Count == 0 && folders.Count == 0)
            {
                return Result.None;
            }

            AssetReferenceSnapshot snapshot = await _references.BuildSnapshotAsync();

            // 削除対象の集合(フォルダは配下のアセットへ展開)。
            var targets = new HashSet<AssetId>(assets.Where(id => id.IsValid));
            if (folders.Count > 0)
            {
                foreach ((AssetId id, AssetRecord record) in snapshot.Records)
                {
                    if (folders.Any(folder => IsUnder(record.Path, folder)))
                    {
                        targets.Add(id);
                    }
                }
            }

            // 被参照 = 対象の外から入ってくる参照元(重複はまとめる)。
            var referencers = new HashSet<AssetId>();
            foreach (AssetId target in targets)
            {
                foreach (AssetId referencer in snapshot.GetReferencers(target))
                {
                    if (!targets.Contains(referencer))
                    {
                        referencers.Add(referencer);
                    }
                }
            }
            if (referencers.Count == 0)
            {
                return Result.None;
            }

            // 索引に無い id(壊れた/削除済み)は Guid 文字列のパスで表示だけする。
            AssetRecord[] referencerRecords = referencers
                .Select(id => snapshot.Records.TryGetValue(id, out AssetRecord record) ? record : new AssetRecord(id.ToString(), id, AssetTypeId.None))
                .OrderBy(r => r.Path, StringComparer.OrdinalIgnoreCase)
                .ToArray();
            AssetRecord[] targetRecords = targets
                .Select(id => snapshot.Records.TryGetValue(id, out AssetRecord record) ? record : new AssetRecord(id.ToString(), id, AssetTypeId.None))
                .OrderBy(r => r.Path, StringComparer.OrdinalIgnoreCase)
                .ToArray();
            return new Result(referencerRecords, targetRecords);
        }

        // 仮想パスの前置き一致(フォルダツリーの IsUnder と同じ規約: 区切りは '/')。
        private static bool IsUnder(string path, string folder) =>
            path.StartsWith(folder + "/", StringComparison.Ordinal);
    }
}
