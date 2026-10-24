using System;
using System.Collections.Generic;
using System.Linq;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// 資産型ごとの「プロジェクト内の数の上限」(<see cref="AssetTypeDescriptor.MaxAssetsPerProject"/>)の検査。
    /// cook の入口が呼び、超えていたら cook を失敗させる(実行時に初めて分かる枠切れを作らない)。
    /// </summary>
    public static class AssetProjectLimits
    {
        /// <summary>
        /// レジストリ(索引済みの全資産)を型ごとに数え、上限を超えた型ごとに 1 件のエラー文を返す。超過が無ければ空。
        /// 型が未登録の資産・上限を宣言していない型は数えない。結果は型の表示名の順(同じ入力なら同じ並び)。
        /// </summary>
        public static IReadOnlyList<string> Validate(IAssetRegistry registry, IAssetTypeRegistry types)
        {
            var counts = new Dictionary<AssetTypeId, int>();
            foreach (AssetRecord record in registry.Enumerate())
            {
                counts[record.TypeId] = counts.TryGetValue(record.TypeId, out int count) ? count + 1 : 1;
            }

            var errors = new List<(string Name, string Message)>();
            foreach (KeyValuePair<AssetTypeId, int> entry in counts)
            {
                if (!types.TryGetTypeByWireId(entry.Key, out Type? type) || type == null
                    || !types.TryGetType(type, out AssetTypeDescriptor descriptor)
                    || descriptor.MaxAssetsPerProject <= 0
                    || entry.Value <= descriptor.MaxAssetsPerProject)
                {
                    continue;
                }
                errors.Add((descriptor.DisplayName,
                    $"{descriptor.DisplayName} の資産がプロジェクト内に {entry.Value} 個あります(上限 {descriptor.MaxAssetsPerProject} 個)。"
                    + "ランタイムはこの型を固定の枠で持つため、上限を超えると枠が足りなくなります。資産を減らしてください。"));
            }
            return errors.OrderBy(e => e.Name, StringComparer.Ordinal).Select(e => e.Message).ToArray();
        }
    }
}
