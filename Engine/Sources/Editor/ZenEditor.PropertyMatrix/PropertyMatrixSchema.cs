using System;
using System.Collections.Generic;
using System.Linq;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Config;

namespace ZenEditor.PropertyMatrix
{
    /// <summary>
    /// マトリクスに載せる複数アセット型のスキーマを 1 つの <see cref="TypeRegistry"/> に束ねたもの。
    /// <see cref="ConfigReflector.BuildSchema"/> は型ごとに独立したレジストリを作るが、詳細パネル
    /// (<c>DetailPanelViewModel</c>)と <c>PropertyHandle</c> はレジストリ 1 個で enum/struct を解決するため、
    /// 全型の型定義を(Id 一致は同内容なので上書きで)合流させる。
    /// 列候補 = 全型に共通するフィールド(名前 + 型が一致)。異種型混在でも共通部分だけ編集できる。
    /// </summary>
    public sealed class PropertyMatrixSchema
    {
        private readonly Dictionary<Type, ZnClass> _classes;

        private PropertyMatrixSchema(TypeRegistry registry, Dictionary<Type, ZnClass> classes, IReadOnlyList<Property> commonFields)
        {
            Registry = registry;
            _classes = classes;
            CommonFields = commonFields;
        }

        /// <summary>全型の enum/struct/class 定義を持つ結合レジストリ。</summary>
        public TypeRegistry Registry { get; }

        /// <summary>全アセット型に共通するトップレベルのフィールド(先頭型の宣言順)。</summary>
        public IReadOnlyList<Property> CommonFields { get; }

        /// <summary>CLR 型 → スキーマクラス。<see cref="Build"/> に渡していない型は例外。</summary>
        public ZnClass ClassOf(Type type) => _classes[type];

        public static PropertyMatrixSchema Build(IReadOnlyList<Type> types)
        {
            var allTypes = new List<ZnType>();
            var classes = new Dictionary<Type, ZnClass>();
            var order = new List<ZnClass>();
            foreach (Type t in types.Distinct())
            {
                ConfigSchema schema = ConfigReflector.BuildSchema(t);
                allTypes.AddRange(schema.Registry.Types.Values);
                // ルートクラス自体もレジストリへ入れておく(FindClass で引けるように)。
                allTypes.Add(schema.Root);
                classes[t] = schema.Root;
                order.Add(schema.Root);
            }
            var registry = new TypeRegistry("property-matrix", allTypes);
            return new PropertyMatrixSchema(registry, classes, CommonFieldsOf(registry, order));
        }

        /// <summary>クラス群の共通フィールド(名前 + 型が全クラスに在るもの)。先頭クラスの並び順。</summary>
        public static IReadOnlyList<Property> CommonFieldsOf(TypeRegistry registry, IReadOnlyList<ZnClass> classes)
        {
            if (classes.Count == 0)
            {
                return Array.Empty<Property>();
            }
            IReadOnlyList<Property> first = registry.GetAllFields(classes[0]);
            if (classes.Count == 1)
            {
                return first;
            }
            var maps = new List<Dictionary<string, Property>>(classes.Count - 1);
            for (int i = 1; i < classes.Count; i++)
            {
                var map = new Dictionary<string, Property>(StringComparer.Ordinal);
                foreach (Property p in registry.GetAllFields(classes[i]))
                {
                    map[p.Name] = p;
                }
                maps.Add(map);
            }
            var result = new List<Property>();
            foreach (Property p in first)
            {
                bool inAll = maps.All(m => m.TryGetValue(p.Name, out Property? q) && SameType(p.Type, q.Type));
                if (inAll)
                {
                    result.Add(p);
                }
            }
            return result;
        }

        private static bool SameType(ZnTypeRef a, ZnTypeRef b) => a.Kind == b.Kind && a.Kind switch
        {
            TypeKind.Enum => a.EnumId == b.EnumId,
            TypeKind.Struct => a.StructId == b.StructId,
            TypeKind.Object => a.ClassId == b.ClassId,
            _ => true,
        };

        /// <summary>
        /// 表の列(ピン留め)にできるフィールドか。配列/集合/連想はセル 1 個に収まらないので詳細パネル側だけで
        /// 編集する(struct は Vector/Color 等の専用編集子があればセルに出る。無ければ要約文字列)。
        /// </summary>
        public static bool IsColumnCandidate(Property p) =>
            p.Type.Kind is not (TypeKind.Array or TypeKind.Set or TypeKind.Map or TypeKind.Unknown);

        /// <summary>セル用の読み取り専用要約(専用編集子の無い struct/配列/未対応型)。</summary>
        public static string Summarize(TypeRegistry registry, ZnTypeRef type, PropertyValue? value)
        {
            switch (value)
            {
                case null:
                    return string.Empty;
                case ScalarValue s:
                    return s.ToString();
                case EnumValue e:
                    if (type.Kind == TypeKind.Enum && type.EnumId is { } eid && registry.FindEnum(eid) is { } en)
                    {
                        ZnEnumEntry? entry = en.Entries.FirstOrDefault(x => x.Value == e.Underlying);
                        if (entry != null)
                        {
                            return entry.Name;
                        }
                    }
                    return e.Underlying.ToString();
                case StructValue sv:
                    // 数値だけの小さな struct(Vector 等)は "(x, y, z)"、それ以外はフィールド数。
                    if (sv.Fields.Count <= 4 && sv.Fields.Values.All(v => v is ScalarValue))
                    {
                        return "(" + string.Join(", ", sv.Fields.Values.Select(v => ((ScalarValue)v).ToString())) + ")";
                    }
                    return "{" + sv.Fields.Count + " fields}";
                case ArrayValue av:
                    return "[" + av.Items.Count + "]";
                case ObjectRefValue o:
                    return o.IsNull ? "None" : o.Display ?? o.Id.ToString();
                default:
                    return value.ToString() ?? string.Empty;
            }
        }
    }
}
