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

        /// <summary>
        /// 位置で要素ごとに上書きできる配列か(<c>ZNPROPERTY(FixedSlots)</c>。要素数と順序を持ち主が決める = マテリアルのスロット)。
        /// それ以外の配列(と集合)は**丸ごと 1 つの上書き**(位置で部分上書きすると、テンプレート側で要素を足し引き・並べ替えたときに
        /// 別の要素へ当たる。Docs/Design/ContainerSerializationKnownIssues.md)。固定スロットの配列は疎に保存される(末尾の空は詰める)ので、
        /// 範囲外の要素は「要素の既定値」として読み書きする。
        /// </summary>
        private static bool IsFixedSlots(Property? owner) =>
            owner != null && (owner.Flags & PropertyFlags.FixedSlots) != 0;

        /// <summary>固定スロットの配列を範囲外まで伸ばす上限(壊れた記録で巨大な配列を作らない)。</summary>
        private const int kMaxFixedSlots = 4096;

        /// <summary>baseline(テンプレート)と current(インスタンスの現状)の差分を葉の単位で列挙する。</summary>
        public static IEnumerable<Override> Diff(
            TypeRegistry registry, ZnClass cls, StructValue baseline, StructValue current)
        {
            foreach (Property field in registry.GetAllFields(cls))
            {
                PropertyValue b = baseline.Field(field.Name) ?? DefaultOf(registry, field);
                PropertyValue c = current.Field(field.Name) ?? DefaultOf(registry, field);
                foreach (Override result in DiffValue(registry, field, field.Name, field.Type, b, c))
                {
                    yield return result;
                }
            }
        }

        private static IEnumerable<Override> DiffValue(
            TypeRegistry registry, Property? owner, string path, ZnTypeRef type, PropertyValue baseline, PropertyValue current)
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
                        foreach (Override result in DiffValue(registry, field, $"{path}.{field.Name}", field.Type, b, c))
                        {
                            yield return result;
                        }
                    }
                    break;

                case TypeKind.Array when IsFixedSlots(owner) && type.Element is { } slotType:
                    // 固定スロット: スロット番号ごと。疎な保存なので、長い方に合わせて範囲外は要素の既定値と比べる。
                    {
                        var ba = baseline as ArrayValue;
                        var ca = current as ArrayValue;
                        int count = Math.Max(ba?.Items.Count ?? 0, ca?.Items.Count ?? 0);
                        for (int i = 0; i < count; i++)
                        {
                            PropertyValue b = ba != null && i < ba.Items.Count ? ba.Items[i] : DefaultValues.ForType(registry, slotType);
                            PropertyValue c = ca != null && i < ca.Items.Count ? ca.Items[i] : DefaultValues.ForType(registry, slotType);
                            foreach (Override result in DiffValue(registry, null, $"{path}[{i}]", slotType, b, c))
                            {
                                yield return result;
                            }
                        }
                    }
                    break;

                case TypeKind.Array or TypeKind.Set:
                    // 位置で識別しない配列 = 丸ごと 1 つの上書き。
                    if (!PropertyValueComparer.Equal(baseline, current))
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
        /// 記録されたパスを今の規則の形へ揃える: フィールド名の alias を現行名へ、固定スロットでない配列の要素(<c>_items[0]</c>)を
        /// 配列全体(<c>_items</c>)へ。解決できなければ null(宛先が消えた = 記録はそのまま持ち越す)。
        /// 旧形式(長さが同じ配列を位置で要素ごとに上書きしていた)の記録は、読み込んだ見た目のまま配列全体の上書きへ移る。
        /// </summary>
        public static string? Canonicalize(TypeRegistry registry, ZnClass cls, string path)
        {
            IReadOnlyList<string> tokens = Tokenize(path);
            if (tokens.Count == 0 || ResolveField(registry.GetAllFields(cls), tokens[0]) is not { } field)
            {
                return null;
            }
            var builder = new System.Text.StringBuilder(field.Name);
            ZnTypeRef type = field.Type;
            Property? owner = field;
            for (int i = 1; i < tokens.Count; i++)
            {
                string token = tokens[i];
                if (token.StartsWith('['))
                {
                    if (type.Kind is not (TypeKind.Array or TypeKind.Set) || type.Element is not { } element)
                    {
                        return null;
                    }
                    if (!IsFixedSlots(owner))
                    {
                        return builder.ToString(); // 配列全体の上書きへ
                    }
                    builder.Append(token);
                    type = element;
                    owner = null;
                    continue;
                }
                if (registry.Resolve(type) is not ZnStruct st || ResolveField(st.Fields, token) is not { } member)
                {
                    return null;
                }
                builder.Append('.').Append(member.Name);
                type = member.Type;
                owner = member;
            }
            return builder.ToString();
        }

        /// <summary>
        /// 上書き(パス + JSON)をコンポーネントの値へ適用する。宛先が解決できなければ false(壊れた上書きは無視)。
        /// パスのフィールドセグメントは alias(リネームの読み互換)でも解決される — 適用は常に現行名側へ入る
        /// (保存の側は <see cref="Canonicalize"/> で現行名のパスへ揃える)。
        /// </summary>
        /// <param name="transform">
        /// 取り込んだ値を代入する前に通す変換(葉の型つき)。オブジェクト参照のスコープ合成
        /// (上書きを保存したドキュメントのスコープ → 実体化先のスコープ)に使う。null = 変換なし。
        /// </param>
        public static bool TryApply(
            TypeRegistry registry, ZnClass cls, StructValue target, string path, string valueJson,
            Func<ZnTypeRef, PropertyValue, PropertyValue>? transform = null)
        {
            if (!TryNavigate(registry, cls, target, path, write: true, out Action<PropertyValue>? assign, out _, out ZnTypeRef type))
            {
                return false;
            }
            if (PropertyValueJson.Import(valueJson, type, registry) is not { } imported)
            {
                return false; // 型が変わった等 —— 上書きを捨てて既定のまま(落とさない)
            }
            assign!(transform != null ? transform(type, imported) : imported);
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
            return ReferenceEquals(next, current) || TrySet(registry, cls, target, path, next);
        }

        /// <summary>パスへ値をそのまま代入する(TryApply の JSON を介さない版)。宛先が解決できなければ false。</summary>
        public static bool TrySet(TypeRegistry registry, ZnClass cls, StructValue target, string path, PropertyValue value)
        {
            if (!TryNavigate(registry, cls, target, path, write: true, out Action<PropertyValue>? assign, out _, out _))
            {
                return false;
            }
            assign!(value);
            return true;
        }

        /// <summary>
        /// パスが指す現在値を読む(上書きの書き出し用)。宛先が解決できなければ false(配列が縮んだ・型が変わった等)。
        /// 欠けているフィールドはスキーマ既定として、固定スロットの範囲外は要素の既定値として読む(<see cref="Diff"/> と同じ規則)。
        /// </summary>
        public static bool TryGet(
            TypeRegistry registry, ZnClass cls, StructValue source, string path, out PropertyValue value, out ZnTypeRef type) =>
            TryNavigate(registry, cls, source, path, write: false, out _, out value, out type);

        /// <summary>
        /// パスを辿る。write = 欠けたフィールドを実体化し、固定スロットの配列を範囲外まで既定値で伸ばす(代入できる宛先を作る)。
        /// write = false は値を変えない(欠け・範囲外は既定値を返す)。
        /// </summary>
        private static bool TryNavigate(
            TypeRegistry registry, ZnClass cls, StructValue target, string path, bool write,
            out Action<PropertyValue>? assign, out PropertyValue value, out ZnTypeRef type)
        {
            assign = null;
            value = null!;
            type = default!;
            IReadOnlyList<string> tokens = Tokenize(path);
            if (tokens.Count == 0 || ResolveField(registry.GetAllFields(cls), tokens[0]) is not { } field)
            {
                return false;
            }
            type = field.Type;
            Property? owner = field;
            PropertyValue current = target.Field(field.Name) ?? DefaultOf(registry, field);
            if (write)
            {
                target.Fields[field.Name] = current;
            }
            Action<PropertyValue> setter = v => target.Fields[field.Name] = v;
            for (int i = 1; i < tokens.Count; i++)
            {
                string token = tokens[i];
                if (token.StartsWith('['))
                {
                    if (type.Element is not { } element
                        || !int.TryParse(token.AsSpan(1, token.Length - 2), out int index)
                        || index < 0)
                    {
                        return false;
                    }
                    bool fixedSlots = IsFixedSlots(owner);
                    if (current is not ArrayValue array)
                    {
                        if (!fixedSlots)
                        {
                            return false;
                        }
                        array = new ArrayValue();
                        if (write)
                        {
                            setter(array);
                        }
                    }
                    if (index >= array.Items.Count)
                    {
                        if (!fixedSlots || index >= kMaxFixedSlots)
                        {
                            return false;
                        }
                        if (!write)
                        {
                            type = element;
                            current = DefaultValues.ForType(registry, element); // 疎な保存の範囲外 = 既定
                            setter = _ => { };
                            owner = null;
                            continue;
                        }
                        while (array.Items.Count <= index)
                        {
                            array.Items.Add(DefaultValues.ForType(registry, element));
                        }
                    }
                    type = element;
                    owner = null;
                    ArrayValue items = array;
                    setter = v => items.Items[index] = v;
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
                owner = member;
                // alias 経由でも値の置き場は常に現行名(member.Name)。
                PropertyValue child = structValue.Field(member.Name) ?? DefaultOf(registry, member);
                if (write)
                {
                    structValue.Fields[member.Name] = child;
                }
                setter = v => structValue.Fields[member.Name] = v;
                current = child;
            }
            assign = setter;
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
