using System.Collections.Generic;
using System.Globalization;
using System.Linq;
using System.Text.Json.Nodes;

namespace ZenEditor.Reflection
{
    /// <summary>
    /// 宣言(<see cref="Property"/>)と値(<see cref="StructValue"/>)から「項目の説明」(型・制約・既定値・今の値)と JSON を作る。
    /// 材料は詳細パネルと同じ(スキーマの Meta = ClampMin / ClampMax / Units、enum と SubclassOf の候補、ReadOnly)。
    /// ScriptData・コンポーネント・CLR のアセット(<see cref="Config.ConfigReflector"/> のスキーマ)が同じものを使う。
    /// </summary>
    public static class PropertyDescriptions
    {
        public sealed record FieldInfo(
            string Name, string Type, JsonNode? Default, JsonNode? Value,
            double? Min, double? Max, string? Units, IReadOnlyList<string>? Choices, string? AssetType, bool ReadOnly);

        /// <summary>全項目。値の無い項目は既定値を今の値として出す(詳細パネルと同じ見え方)。</summary>
        public static IReadOnlyList<FieldInfo> Describe(TypeRegistry registry, IReadOnlyList<Property> fields, StructValue? current, StructValue? defaults) =>
            fields.Select(f => Describe(registry, f, f.Type, current?.Field(f.Name), defaults?.Field(f.Name))).ToList();

        /// <summary>1 項目。<paramref name="type"/> = 指した値の型(配列の要素を指すときは宣言と違う)。値が無ければ既定値を今の値にする。</summary>
        public static FieldInfo Describe(TypeRegistry registry, Property field, ZnTypeRef type, PropertyValue? value, PropertyValue? defaultValue)
        {
            JsonNode? def = ToNode(defaultValue);
            // CLR のアセット参照(AssetId / HardAssetId<T>)は型アダプタが文字列 + Meta["AssetType"](参照先の型。空 = 任意)で表す。
            string? assetType = type.IsResourceRef ? type.ResourceTypeId.ToString()
                : field.Meta.TryGetValue("AssetType", out string? clrTarget) ? (clrTarget.Length > 0 ? clrTarget : "*")
                : null;
            return new FieldInfo(
                field.Name,
                assetType != null ? "asset:" + assetType : TypeName(registry, type),
                def,
                ToNode(value) ?? def?.DeepClone(),
                Meta(field, "ClampMin"), Meta(field, "ClampMax"),
                field.Meta.TryGetValue("Units", out string? units) ? units : null,
                Choices(registry, type),
                assetType,
                (field.Flags & PropertyFlags.ReadOnly) != 0);
        }

        /// <summary>全項目の今の値を JSON オブジェクトに(宣言の順。値の無い項目は既定値)。</summary>
        public static JsonObject ToJson(IReadOnlyList<Property> fields, StructValue? current, StructValue? defaults)
        {
            var obj = new JsonObject();
            foreach (Property field in fields)
            {
                obj[field.Name] = ToNode(current?.Field(field.Name)) ?? ToNode(defaults?.Field(field.Name));
            }
            return obj;
        }

        /// <summary>スキーマの数値メタ(ClampMin など)。無い・数でないときは null。</summary>
        public static double? Meta(Property field, string key) =>
            field.Meta.TryGetValue(key, out string? text) && double.TryParse(text, NumberStyles.Float, CultureInfo.InvariantCulture, out double d) ? d : null;

        /// <summary>応答に出す型名(`float` / `enum:…` / `struct:…` / `array&lt;…&gt;` / `asset:…` / `subclassOf:…`)。</summary>
        public static string TypeName(TypeRegistry registry, ZnTypeRef type)
        {
            if (type.IsResourceRef)
            {
                return "asset:" + type.ResourceTypeId;
            }
            if (type.IsTypeReference)
            {
                return "subclassOf:" + type.SubclassBaseName;
            }
            return type.Kind switch
            {
                TypeKind.Bool => "bool",
                TypeKind.Int => "int",
                TypeKind.Float => "float",
                TypeKind.Double => "double",
                TypeKind.String or TypeKind.Name => "string",
                TypeKind.Enum => "enum:" + (type.EnumId?.ToString() ?? "?"),
                TypeKind.Struct => "struct:" + (type.StructId?.ToString() ?? "?"),
                TypeKind.Array or TypeKind.Set => "array<" + (type.Element != null ? TypeName(registry, type.Element) : "?") + ">",
                TypeKind.Map => "map",
                _ => type.Kind.ToString().ToLowerInvariant(),
            };
        }

        /// <summary>値を JSON に(<see cref="PropertyValueJson"/> と同じ表現)。null や書き出せない値は null。</summary>
        public static JsonNode? ToNode(PropertyValue? value)
        {
            if (value == null)
            {
                return null;
            }
            try
            {
                return JsonNode.Parse(PropertyValueJson.Export(value));
            }
            catch (System.Text.Json.JsonException)
            {
                return null;
            }
        }

        private static IReadOnlyList<string>? Choices(TypeRegistry registry, ZnTypeRef type)
        {
            if (type.Kind == TypeKind.Enum && type.EnumId is { } eid && registry.FindEnum(eid) is { } e)
            {
                return e.Entries.Select(x => x.Name).ToList();
            }
            if (type.IsTypeReference)
            {
                return TypeReferences.Candidates(registry, type.SubclassBaseName!).Select(c => c.Name).ToList();
            }
            return null;
        }
    }
}
