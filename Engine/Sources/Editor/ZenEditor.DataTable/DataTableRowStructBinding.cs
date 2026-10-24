using System.Collections.Generic;
using ZenEditor.Reflection;

namespace ZenEditor.DataTable
{
    /// <summary>
    /// C++ 反射構造体(schema.json の <see cref="ZnStruct"/>)と表の列との対応(UE の「行構造体」に相当)。
    /// <list type="bullet">
    ///   <item>列名 = フィールド名(束縛のキー)。列型はフィールドの <see cref="TypeKind"/> から決める。</item>
    ///   <item>写せないフィールド(入れ子 struct / コンテナ / Object)は列にしない。1 本も写せない構造体は候補に出さない。</item>
    ///   <item>行構造体を「これは DataTable 用」と印付ける C++ 側の属性はまだ無い(全 ZnStruct が候補。将来 ZNSTRUCT の属性で絞る)。</item>
    /// </list>
    /// </summary>
    public static class DataTableRowStructBinding
    {
        /// <summary>フィールド型 → 列型。写せない型は null。</summary>
        public static DataTableColumnType? ColumnTypeOf(ZnTypeRef type)
        {
            if (type.IsResourceRef) { return DataTableColumnType.Asset; }
            return type.Kind switch
            {
                TypeKind.Bool => DataTableColumnType.Bool,
                TypeKind.Int => DataTableColumnType.Int,
                TypeKind.Float or TypeKind.Double => DataTableColumnType.Float,
                TypeKind.String or TypeKind.Name => DataTableColumnType.String,
                // enum は項目名を文字列で持つ(専用の列型は後続)。
                TypeKind.Enum => DataTableColumnType.String,
                _ => null,
            };
        }

        /// <summary>構造体のフィールドを列定義へ写す(順序はフィールド宣言順・既定値はスキーマの既定)。</summary>
        public static List<DataTableColumn> ColumnsFrom(ZnStruct rowStruct, TypeRegistry? registry = null)
        {
            var columns = new List<DataTableColumn>();
            foreach (Property field in rowStruct.Fields)
            {
                if (field.HasFlag(PropertyFlags.Transient)) { continue; }
                DataTableColumnType? type = ColumnTypeOf(field.Type);
                if (type == null) { continue; }
                columns.Add(new DataTableColumn
                {
                    Name = field.Name,
                    Type = type.Value,
                    Default = DefaultTextOf(field, type.Value, registry),
                });
            }
            return columns;
        }

        /// <summary>候補になる構造体(写せる列が 1 本以上あるもの)。名前順。</summary>
        public static List<ZnStruct> Candidates(TypeRegistry registry)
        {
            var list = new List<ZnStruct>();
            foreach (ZnType t in registry.Types.Values)
            {
                if (t is ZnStruct s && ColumnsFrom(s, registry).Count > 0) { list.Add(s); }
            }
            list.Sort((a, b) => string.CompareOrdinal(a.Name, b.Name));
            return list;
        }

        private static string DefaultTextOf(Property field, DataTableColumnType type, TypeRegistry? registry)
        {
            string fallback = DataTableAsset.DefaultValueOf(type);
            switch (field.Default)
            {
                case ScalarValue sv:
                    return DataTableAsset.TryNormalize(type, System.Convert.ToString(sv.Boxed, System.Globalization.CultureInfo.InvariantCulture), out string n) ? n : fallback;
                case EnumValue ev:
                    if (field.Type.EnumId is { } enumId && registry?.FindEnum(enumId) is { } e)
                    {
                        foreach (ZnEnumEntry entry in e.Entries)
                        {
                            if (entry.Value == ev.Underlying) { return entry.Name; }
                        }
                    }
                    return ev.Underlying.ToString(System.Globalization.CultureInfo.InvariantCulture);
                default:
                    return fallback;
            }
        }
    }
}
