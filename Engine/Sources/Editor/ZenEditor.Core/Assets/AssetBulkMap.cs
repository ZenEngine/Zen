using System;
using System.Collections.Concurrent;
using System.Collections.Generic;
using System.Linq;
using System.Reflection;
using ZenEditor.Core.Serialization;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// 宣言的 bulk スロット(<c>[ZnProperty]</c> 付き <see cref="AssetBulkData"/> プロパティ)の
    /// 発見と束縛。旧 <c>IAssetWithSourceBulk</c>(単一 bulk・手書き配線)の置き換え。
    ///
    /// - スロット = payload の <c>[ZnProperty]</c> オブジェクトグラフを再帰して見つかる
    ///   AssetBulkData プロパティ。キーは宣言パス(例 <c>"Geometry"</c> / <c>"SourceData.Pixels"</c>)
    /// - <c>List&lt;AssetBulkData&gt;</c> プロパティは**可変個スロット**: 要素ごとに
    ///   <c>"GeometryLods[000]"</c> 形式(0 詰め 3 桁 = ordinal 順と数値順が一致)の行になる。
    ///   個数は任意(離散 LOD 等。SkinnedMeshLod.md)
    /// - ディスクとの束縛は BulkNames セクション(パス名)で行う=スロットの追加/削除に耐える。
    ///   リネームは <see cref="ZnPropertyAliasAttribute"/> が末端セグメントに効く(リストは対象外)
    /// - 旧形式(無名 bulk)は「宣言スロットが 1 個なら行 0」の互換束縛(再保存で名前付きへ移行)
    ///
    /// 制約(fail-loud): リスト以外のコレクション要素・多相(abstract 宣言)メンバ配下の bulk は非対応。
    /// </summary>
    public static class AssetBulkMap
    {
        /// <summary>
        /// bulk スロット 1 個(型ごとにキャッシュ)。Intermediates を辿った先の Leaf が実体。
        /// IsList = Leaf が List&lt;AssetBulkData&gt;(要素ごとに "[NNN]" 行になる可変個スロット)。
        /// </summary>
        private sealed record Slot(
            string Path, PropertyInfo[] Intermediates, PropertyInfo Leaf, string[] LeafAliases, bool IsList);

        private static readonly ConcurrentDictionary<Type, Slot[]> SlotCache = new();

        /// <summary>アセット(実型)の非 null bulk をパス ordinal 順で列挙する(保存用)。</summary>
        public static IReadOnlyList<(string Path, AssetBulkData Bulk)> Collect(object asset)
        {
            var result = new List<(string, AssetBulkData)>();
            foreach (Slot slot in SlotsOf(asset.GetType()))
            {
                object? owner = ResolveOwner(asset, slot, create: false);
                if (owner == null)
                {
                    continue;
                }
                if (slot.IsList)
                {
                    if (slot.Leaf.GetValue(owner) is System.Collections.IList list)
                    {
                        for (int i = 0; i < list.Count; ++i)
                        {
                            // null 要素は行を作らない(歯抜けは読み側で null のまま復元される)。
                            if (list[i] is AssetBulkData element)
                            {
                                result.Add(($"{slot.Path}[{i:D3}]", element));
                            }
                        }
                    }
                }
                else if (slot.Leaf.GetValue(owner) is AssetBulkData bulk)
                {
                    result.Add((slot.Path, bulk));
                }
            }
            // 決定性+リスト要素の数値順(0 詰め 3 桁なので ordinal = 数値順)。
            result.Sort(static (a, b) => string.CompareOrdinal(a.Item1, b.Item1));
            return result;
        }

        /// <summary>宣言パス(または末端 alias 差し替えパス)のスロットへ bulk を差し戻す。未知パスは false。</summary>
        public static bool TryAttach(object asset, string path, AssetBulkData bulk)
        {
            foreach (Slot slot in SlotsOf(asset.GetType()))
            {
                if (slot.IsList)
                {
                    if (!TryParseListIndex(slot, path, out int index))
                    {
                        continue;
                    }
                    object listOwner = ResolveOwner(asset, slot, create: true)!;
                    if (slot.Leaf.GetValue(listOwner) is not System.Collections.IList list)
                    {
                        list = (System.Collections.IList)Activator.CreateInstance(slot.Leaf.PropertyType)!;
                        slot.Leaf.SetValue(listOwner, list);
                    }
                    while (list.Count <= index)
                    {
                        list.Add(null);
                    }
                    list[index] = bulk;
                    return true;
                }
                if (!MatchesPath(slot, path))
                {
                    continue;
                }
                object owner = ResolveOwner(asset, slot, create: true)!;
                slot.Leaf.SetValue(owner, bulk);
                return true;
            }
            return false;
        }

        /// <summary>"&lt;slot.Path&gt;[NNN]" を解析する(桁数は任意。負値/非数値は不成立)。</summary>
        private static bool TryParseListIndex(Slot slot, string path, out int index)
        {
            index = 0;
            if (!path.StartsWith(slot.Path, StringComparison.Ordinal)
                || path.Length < slot.Path.Length + 3
                || path[slot.Path.Length] != '[' || path[^1] != ']')
            {
                return false;
            }
            ReadOnlySpan<char> digits = path.AsSpan(slot.Path.Length + 1, path.Length - slot.Path.Length - 2);
            return int.TryParse(digits, System.Globalization.NumberStyles.None,
                System.Globalization.CultureInfo.InvariantCulture, out index) && index >= 0;
        }

        /// <summary>旧形式(無名 bulk)の互換束縛: 宣言スロットがちょうど 1 個のときだけ行 0 を差し戻す。</summary>
        public static bool TryAttachLegacySingle(object asset, AssetBulkData bulk)
        {
            Slot[] slots = SlotsOf(asset.GetType());
            if (slots.Length != 1)
            {
                return false;
            }
            object owner = ResolveOwner(asset, slots[0], create: true)!;
            slots[0].Leaf.SetValue(owner, bulk);
            return true;
        }

        /// <summary>型の宣言スロット数(テスト/診断用)。</summary>
        public static int SlotCount(Type type) => SlotsOf(type).Length;

        // ===== 発見(型ごとに 1 回) =====

        private static Slot[] SlotsOf(Type type) => SlotCache.GetOrAdd(type, static t =>
        {
            var slots = new List<Slot>();
            var chain = new List<PropertyInfo>();
            var visiting = new HashSet<Type> { t };
            Walk(t, chain, visiting, slots);
            return slots.OrderBy(s => s.Path, StringComparer.Ordinal).ToArray(); // 決定性: パス ordinal 昇順
        });

        private static void Walk(Type type, List<PropertyInfo> chain, HashSet<Type> visiting, List<Slot> slots)
        {
            foreach (PropertyInfo property in type.GetProperties(BindingFlags.Public | BindingFlags.Instance))
            {
                if (!property.CanRead || !property.CanWrite
                    || property.GetCustomAttribute<ZnPropertyAttribute>() == null)
                {
                    continue; // オプトイン: bulk スロットも [ZnProperty] が印(payload には自動で載らない)
                }
                if (typeof(AssetBulkData).IsAssignableFrom(property.PropertyType))
                {
                    string[] aliases = property.GetCustomAttributes<ZnPropertyAliasAttribute>()
                        .Select(a => a.FormerName).Distinct(StringComparer.Ordinal).ToArray();
                    string path = string.Join('.', chain.Select(p => p.Name).Append(property.Name));
                    slots.Add(new Slot(path, chain.ToArray(), property, aliases, IsList: false));
                    continue;
                }
                if (IsBulkList(property.PropertyType))
                {
                    // 可変個スロット(List<AssetBulkData>)。要素パスは "[NNN]"(Collect/TryAttach が担う)。
                    string path = string.Join('.', chain.Select(p => p.Name).Append(property.Name));
                    slots.Add(new Slot(path, chain.ToArray(), property, Array.Empty<string>(), IsList: true));
                    continue;
                }
                if (!IsRecursable(property.PropertyType))
                {
                    continue;
                }
                if (!visiting.Add(property.PropertyType))
                {
                    continue; // 循環は打ち切り(bulk は循環グラフに置かない前提)
                }
                chain.Add(property);
                Walk(property.PropertyType, chain, visiting, slots);
                chain.RemoveAt(chain.Count - 1);
                visiting.Remove(property.PropertyType);
            }
        }

        /// <summary>List&lt;AssetBulkData&gt;(またはその派生要素)か=可変個スロット。</summary>
        private static bool IsBulkList(Type type) =>
            type.IsGenericType && type.GetGenericTypeDefinition() == typeof(List<>)
            && typeof(AssetBulkData).IsAssignableFrom(type.GetGenericArguments()[0]);

        /// <summary>ネスト record として bulk を含み得る型だけ再帰する(値/文字列/コレクション/多相は対象外)。</summary>
        private static bool IsRecursable(Type type) =>
            type.IsClass && !type.IsAbstract && type != typeof(string) && type != typeof(byte[])
            && !typeof(System.Collections.IEnumerable).IsAssignableFrom(type);

        // ===== 束縛 =====

        private static bool MatchesPath(Slot slot, string path)
        {
            if (string.Equals(slot.Path, path, StringComparison.Ordinal))
            {
                return true;
            }
            // 末端セグメントのリネーム互換([ZnPropertyAlias])。中間セグメントの alias は非対応。
            foreach (string alias in slot.LeafAliases)
            {
                string aliasPath = slot.Intermediates.Length == 0
                    ? alias
                    : string.Join('.', slot.Intermediates.Select(p => p.Name).Append(alias));
                if (string.Equals(aliasPath, path, StringComparison.Ordinal))
                {
                    return true;
                }
            }
            return false;
        }

        /// <summary>中間オブジェクトを辿る(create = 読み込み時: null 中間を既定 ctor で生成)。</summary>
        private static object? ResolveOwner(object root, Slot slot, bool create)
        {
            object current = root;
            foreach (PropertyInfo step in slot.Intermediates)
            {
                object? next = step.GetValue(current);
                if (next == null)
                {
                    if (!create)
                    {
                        return null;
                    }
                    next = Activator.CreateInstance(step.PropertyType)
                        ?? throw new InvalidOperationException($"Could not create {step.PropertyType.FullName}.");
                    step.SetValue(current, next);
                }
                current = next;
            }
            return current;
        }
    }
}
