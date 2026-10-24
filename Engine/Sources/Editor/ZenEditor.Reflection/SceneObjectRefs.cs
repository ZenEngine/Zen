using System;
using System.Collections.Generic;

namespace ZenEditor.Reflection
{
    /// <summary>
    /// 値ツリーの中のオブジェクト参照(<see cref="ZnTypeRef.IsObjectRef"/>)を**型に従って**列挙・書き換えする。
    /// 構造体の中・配列の要素まで降りる。Prefab のインスタンス化(連鎖の前置)・cook(identity → cooked id)・
    /// 複製 / Prefab 化の付け替え(旧 → 新)が同じ走査を共用する。
    /// </summary>
    public static class SceneObjectRefs
    {
        /// <summary>
        /// コンポーネントの値の中の全参照へ <paramref name="map"/> を適用する。戻り値 = 1 つでも値が変わったか。
        /// 形式が壊れた文字列は触らない(黙って消さない)。
        /// </summary>
        public static bool Rewrite(
            ZnClass type, StructValue values, TypeRegistry registry, Func<SceneObjectRef, SceneObjectRef> map)
        {
            bool changed = false;
            foreach (Property field in registry.GetAllFields(type))
            {
                changed |= RewriteField(field.Type, values, field.Name, registry, map);
            }
            return changed;
        }

        /// <summary>
        /// 値 1 個(型つき)の中の全参照へ <paramref name="map"/> を適用し、結果の値を返す(参照そのものなら
        /// 新しい値、コンテナなら中身を書き換えた同じ値)。上書きの葉のように、値だけが手元にある場面用。
        /// </summary>
        public static PropertyValue Map(
            ZnTypeRef type, PropertyValue value, TypeRegistry registry, Func<SceneObjectRef, SceneObjectRef> map)
        {
            if (type.IsObjectRef)
            {
                return TryMap(value, map, out ScalarValue? replaced) ? replaced! : value;
            }
            RewriteValue(type, value, registry, map);
            return value;
        }

        /// <summary>コンポーネントの値の中の、有効な参照を全て列挙する。</summary>
        public static IEnumerable<SceneObjectRef> Enumerate(ZnClass type, StructValue values, TypeRegistry registry)
        {
            var found = new List<SceneObjectRef>();
            Rewrite(type, values, registry, reference =>
            {
                found.Add(reference);
                return reference;
            });
            return found;
        }

        /// <summary>型が(入れ子を含めて)オブジェクト参照を持ち得るか。持たない型の走査を省くための事前判定。</summary>
        public static bool MayContainRefs(ZnTypeRef type, TypeRegistry registry) => MayContainRefs(type, registry, 0);

        private static bool MayContainRefs(ZnTypeRef type, TypeRegistry registry, int depth)
        {
            if (type.IsObjectRef)
            {
                return true;
            }
            if (depth > 16)
            {
                return false; // 再帰的な struct 定義への保険
            }
            if (type.Kind == TypeKind.Array && type.Element != null)
            {
                return MayContainRefs(type.Element, registry, depth + 1);
            }
            if (type.Kind == TypeKind.Struct && type.StructId is { } structId && registry.FindStruct(structId) is { } definition)
            {
                foreach (Property field in definition.Fields)
                {
                    if (MayContainRefs(field.Type, registry, depth + 1))
                    {
                        return true;
                    }
                }
            }
            return false;
        }

        private static bool RewriteField(
            ZnTypeRef type, StructValue owner, string name, TypeRegistry registry, Func<SceneObjectRef, SceneObjectRef> map)
        {
            if (owner.Field(name) is not { } value)
            {
                return false;
            }
            if (type.IsObjectRef)
            {
                if (TryMap(value, map, out ScalarValue? replaced))
                {
                    owner.Fields[name] = replaced!;
                    return true;
                }
                return false;
            }
            return RewriteValue(type, value, registry, map);
        }

        private static bool RewriteValue(
            ZnTypeRef type, PropertyValue value, TypeRegistry registry, Func<SceneObjectRef, SceneObjectRef> map)
        {
            bool changed = false;
            if (type.Kind == TypeKind.Array && type.Element != null && value is ArrayValue array)
            {
                for (int i = 0; i < array.Items.Count; i++)
                {
                    if (type.Element.IsObjectRef)
                    {
                        if (TryMap(array.Items[i], map, out ScalarValue? replaced))
                        {
                            array.Items[i] = replaced!;
                            changed = true;
                        }
                    }
                    else
                    {
                        changed |= RewriteValue(type.Element, array.Items[i], registry, map);
                    }
                }
            }
            else if (type.Kind == TypeKind.Struct && value is StructValue nested
                && type.StructId is { } structId && registry.FindStruct(structId) is { } definition)
            {
                foreach (Property field in definition.Fields)
                {
                    changed |= RewriteField(field.Type, nested, field.Name, registry, map);
                }
            }
            return changed;
        }

        private static bool TryMap(PropertyValue value, Func<SceneObjectRef, SceneObjectRef> map, out ScalarValue? replaced)
        {
            replaced = null;
            if (value is not ScalarValue scalar
                || !SceneObjectRef.TryParse(scalar.AsString(), out SceneObjectRef current)
                || !current.IsValid)
            {
                return false;
            }
            SceneObjectRef mapped = map(current);
            if (mapped == current)
            {
                return false;
            }
            replaced = new ScalarValue(mapped.ToString()) { IsMultiple = scalar.IsMultiple };
            return true;
        }
    }
}
