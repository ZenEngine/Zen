using System;
using System.Collections.Generic;
using System.Linq;
using ZenEditor.Reflection;

namespace ZenEditor.Prefab
{
    /// <summary>
    /// コンポーネント内のフィールドを**葉の粒度**で指すパス(<c>_translation._x</c> / <c>_overrideMaterials[0]</c>)と、
    /// その diff / 適用。
    ///
    /// <para>
    /// 葉の粒度にするのは、テンプレート側の変更とインスタンス側の上書きが**同じ struct の別成分**だったときに
    /// 両方を生かすため(フィールドまるごとを上書きとして持つと、片方が黙って消える)。
    /// </para>
    ///
    /// <para>
    /// diff は **schema-aware**: <see cref="TypeRegistry.GetAllFields"/> を回し、どちらかに欠けている
    /// フィールドは「スキーマ既定」とみなす。<see cref="StructValue"/> 同士の丸ごと比較はしない
    /// (フィールド集合や配列長の一致を前提にしてしまい、スキーマが動いた瞬間に静かに壊れる)。
    /// </para>
    /// </summary>
    public static class FieldPath
    {
        /// <summary>1 つの上書き(葉のパス + 値 + その型)。</summary>
        public readonly record struct Override(string Path, PropertyValue Value, ZnTypeRef Type);

        /// <summary>baseline(テンプレート)と current(インスタンスの現状)の差分を葉の単位で列挙する。</summary>
        public static IEnumerable<Override> Diff(
            TypeRegistry registry, ZnClass cls, StructValue baseline, StructValue current)
        {
            foreach (Property field in registry.GetAllFields(cls))
            {
                PropertyValue b = baseline.Field(field.Name) ?? DefaultOf(registry, field);
                PropertyValue c = current.Field(field.Name) ?? DefaultOf(registry, field);
                foreach (Override result in DiffValue(registry, field.Name, field.Type, b, c))
                {
                    yield return result;
                }
            }
        }

        private static IEnumerable<Override> DiffValue(
            TypeRegistry registry, string path, ZnTypeRef type, PropertyValue baseline, PropertyValue current)
        {
            switch (type.Kind)
            {
                case TypeKind.Struct
                    when registry.Resolve(type) is ZnStruct st
                         && baseline is StructValue bs && current is StructValue cs:
                    foreach (Property field in st.Fields)
                    {
                        PropertyValue b = bs.Field(field.Name) ?? DefaultOf(registry, field);
                        PropertyValue c = cs.Field(field.Name) ?? DefaultOf(registry, field);
                        foreach (Override result in DiffValue(registry, $"{path}.{field.Name}", field.Type, b, c))
                        {
                            yield return result;
                        }
                    }
                    break;

                case TypeKind.Array or TypeKind.Set when type.Element is { } element:
                    // 長さが同じなら要素ごとに降りる(片方だけ違う要素を上書きにできる)。
                    // 長さが違う = 構造が違うので、配列まるごとを 1 つの上書きにする。
                    if (baseline is ArrayValue ba && current is ArrayValue ca && ba.Items.Count == ca.Items.Count)
                    {
                        for (int i = 0; i < ca.Items.Count; i++)
                        {
                            foreach (Override result in DiffValue(
                                registry, $"{path}[{i}]", element, ba.Items[i], ca.Items[i]))
                            {
                                yield return result;
                            }
                        }
                    }
                    else if (!PropertyValueComparer.Equal(baseline, current))
                    {
                        yield return new Override(path, current, type);
                    }
                    break;

                default:
                    if (!PropertyValueComparer.Equal(baseline, current))
                    {
                        yield return new Override(path, current, type);
                    }
                    break;
            }
        }

        /// <summary>
        /// 上書き(パス + JSON)をコンポーネントの値へ適用する。宛先が解決できなければ false(壊れた上書きは無視)。
        /// パスのフィールドセグメントは alias(リネームの読み互換)でも解決される — 適用は常に現行名側へ入り、
        /// 再保存時の <see cref="Diff"/> が現行名でパスを焼き直す。
        /// </summary>
        /// <param name="transform">
        /// 取り込んだ値を代入する前に通す変換(葉の型つき)。オブジェクト参照のスコープ合成
        /// (上書きを保存したドキュメントのスコープ → 実体化先のスコープ)に使う。null = 変換なし。
        /// </param>
        public static bool TryApply(
            TypeRegistry registry, ZnClass cls, StructValue target, string path, string valueJson,
            Func<ZnTypeRef, PropertyValue, PropertyValue>? transform = null)
        {
            IReadOnlyList<string> tokens = Tokenize(path);
            if (tokens.Count == 0
                || ResolveField(registry.GetAllFields(cls), tokens[0]) is not { } field)
            {
                return false;
            }

            ZnTypeRef type = field.Type;
            PropertyValue current = target.Field(field.Name) ?? DefaultOf(registry, field);
            target.Fields[field.Name] = current;
            Action<PropertyValue> assign = value => target.Fields[field.Name] = value;

            for (int i = 1; i < tokens.Count; i++)
            {
                string token = tokens[i];
                if (token.StartsWith('['))
                {
                    if (current is not ArrayValue array
                        || type.Element is not { } element
                        || !int.TryParse(token.AsSpan(1, token.Length - 2), out int index)
                        || index < 0 || index >= array.Items.Count)
                    {
                        return false;
                    }
                    type = element;
                    assign = value => array.Items[index] = value;
                    current = array.Items[index];
                    continue;
                }

                if (current is not StructValue structValue
                    || registry.Resolve(type) is not ZnStruct st
                    || ResolveField(st.Fields, token) is not { } member)
                {
                    return false;
                }
                type = member.Type;
                // alias 経由でも値の置き場は常に現行名(member.Name)。
                PropertyValue child = structValue.Field(member.Name) ?? DefaultOf(registry, member);
                structValue.Fields[member.Name] = child;
                assign = value => structValue.Fields[member.Name] = value;
                current = child;
            }

            if (PropertyValueJson.Import(valueJson, type, registry) is not { } imported)
            {
                return false; // 型が変わった等 —— 上書きを捨てて既定のまま(落とさない)
            }
            assign(transform != null ? transform(type, imported) : imported);
            return true;
        }

        /// <summary>
        /// パスが指す現在値を <paramref name="transform"/>(葉の型つき)で置き換える。宛先が解決できなければ false。
        /// 上書きされたパスの値だけに変換を掛けたいとき(写しの参照の付け替え)。
        /// </summary>
        public static bool TryTransform(
            TypeRegistry registry, ZnClass cls, StructValue target, string path, Func<ZnTypeRef, PropertyValue, PropertyValue> transform)
        {
            if (!TryGet(registry, cls, target, path, out PropertyValue current, out ZnTypeRef type))
            {
                return false;
            }
            PropertyValue next = transform(type, current);
            return ReferenceEquals(next, current) || TryApplyValue(registry, cls, target, path, next);
        }

        // パスへ値をそのまま代入する(TryApply の JSON を介さない版)。
        private static bool TryApplyValue(TypeRegistry registry, ZnClass cls, StructValue target, string path, PropertyValue value)
        {
            IReadOnlyList<string> tokens = Tokenize(path);
            if (tokens.Count == 0 || ResolveField(registry.GetAllFields(cls), tokens[0]) is not { } field)
            {
                return false;
            }
            ZnTypeRef type = field.Type;
            PropertyValue current = target.Field(field.Name) ?? DefaultOf(registry, field);
            target.Fields[field.Name] = current;
            Action<PropertyValue> assign = v => target.Fields[field.Name] = v;
            for (int i = 1; i < tokens.Count; i++)
            {
                string token = tokens[i];
                if (token.StartsWith('['))
                {
                    if (current is not ArrayValue array
                        || type.Element is not { } element
                        || !int.TryParse(token.AsSpan(1, token.Length - 2), out int index)
                        || index < 0 || index >= array.Items.Count)
                    {
                        return false;
                    }
                    type = element;
                    assign = v => array.Items[index] = v;
                    current = array.Items[index];
                    continue;
                }
                if (current is not StructValue structValue
                    || registry.Resolve(type) is not ZnStruct st
                    || ResolveField(st.Fields, token) is not { } member)
                {
                    return false;
                }
                type = member.Type;
                PropertyValue child = structValue.Field(member.Name) ?? DefaultOf(registry, member);
                structValue.Fields[member.Name] = child;
                assign = v => structValue.Fields[member.Name] = v;
                current = child;
            }
            assign(value);
            return true;
        }

        /// <summary>
        /// パスが指す現在値を読む(上書きの書き出し用)。宛先が解決できなければ false(配列が縮んだ・型が変わった等)。
        /// 欠けているフィールドはスキーマ既定として読む(<see cref="Diff"/> と同じ規則)。
        /// </summary>
        public static bool TryGet(
            TypeRegistry registry, ZnClass cls, StructValue source, string path, out PropertyValue value, out ZnTypeRef type)
        {
            value = null!;
            type = default!;
            IReadOnlyList<string> tokens = Tokenize(path);
            if (tokens.Count == 0 || ResolveField(registry.GetAllFields(cls), tokens[0]) is not { } field)
            {
                return false;
            }
            type = field.Type;
            PropertyValue current = source.Field(field.Name) ?? DefaultOf(registry, field);
            for (int i = 1; i < tokens.Count; i++)
            {
                string token = tokens[i];
                if (token.StartsWith('['))
                {
                    if (current is not ArrayValue array
                        || type.Element is not { } element
                        || !int.TryParse(token.AsSpan(1, token.Length - 2), out int index)
                        || index < 0 || index >= array.Items.Count)
                    {
                        return false;
                    }
                    type = element;
                    current = array.Items[index];
                    continue;
                }
                if (current is not StructValue structValue
                    || registry.Resolve(type) is not ZnStruct st
                    || ResolveField(st.Fields, token) is not { } member)
                {
                    return false;
                }
                type = member.Type;
                current = structValue.Field(member.Name) ?? DefaultOf(registry, member);
            }
            value = current;
            return true;
        }

        /// <summary><paramref name="path"/> が <paramref name="ancestor"/> 自身か、その内側(struct の子・配列の要素)か。</summary>
        public static bool IsSameOrInside(string path, string ancestor) =>
            path.Length == ancestor.Length
                ? string.Equals(path, ancestor, StringComparison.Ordinal)
                : path.Length > ancestor.Length
                  && path.StartsWith(ancestor, StringComparison.Ordinal)
                  && path[ancestor.Length] is '.' or '[';

        // "_a.b[2]._c" → ["_a", "b", "[2]", "_c"]
        private static IReadOnlyList<string> Tokenize(string path)
        {
            var tokens = new List<string>();
            int start = 0;
            for (int i = 0; i < path.Length; i++)
            {
                char c = path[i];
                if (c == '.')
                {
                    Emit(i);
                    start = i + 1;
                }
                else if (c == '[')
                {
                    Emit(i);
                    int close = path.IndexOf(']', i);
                    if (close < 0)
                    {
                        return Array.Empty<string>();
                    }
                    tokens.Add(path[i..(close + 1)]);
                    i = close;
                    start = close + 1;
                }
            }
            Emit(path.Length);
            return tokens;

            void Emit(int end)
            {
                if (end > start)
                {
                    tokens.Add(path[start..end]);
                }
            }
        }

        private static PropertyValue DefaultOf(TypeRegistry registry, Property field) =>
            field.Default?.Clone() ?? DefaultValues.ForType(registry, field.Type);

        /// <summary>フィールド名を現行名 → alias の順で解決する(codec の保存データ読みと同じ規則)。</summary>
        private static Property? ResolveField(IReadOnlyList<Property> fields, string name)
        {
            foreach (Property field in fields)
            {
                if (field.Name == name)
                {
                    return field;
                }
            }
            foreach (Property field in fields)
            {
                if (field.MatchesName(name))
                {
                    return field;
                }
            }
            return null;
        }
    }
}
