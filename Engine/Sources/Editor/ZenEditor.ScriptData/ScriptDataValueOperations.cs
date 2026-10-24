using System;
using System.Collections.Generic;
using System.Globalization;
using System.Linq;
using System.Text.Json.Nodes;
using ZenEditor.Reflection;

namespace ZenEditor.ScriptData
{
    /// <summary>
    /// ScriptData の値の読み書き(assets.describe / get / set。Docs/Design/AgentOperations.md §8・GameVerificationLoop.md §8)。
    /// スキーマの出どころはスクリプト型 schema(<see cref="TypeRegistry"/>)= エディタの詳細パネルと同じ。制約(ClampMin/ClampMax/Units)は
    /// <see cref="Property.Meta"/> から。値は JSON(<see cref="PropertyValueJson"/> と同じ表現)で受け渡す。
    /// ハンドラ(CLI = ファイル直書き / エディタ = IAssetManager)は薄い皮で、検証と変更の計算はここに 1 つ。
    /// </summary>
    public static class ScriptDataValueOperations
    {
        public sealed record FieldInfo(
            string Name, string Type, JsonNode? Default, JsonNode? Value,
            double? Min, double? Max, string? Units, IReadOnlyList<string>? Choices, string? AssetType, bool ReadOnly);

        public sealed record FieldChange(string Name, JsonNode? Before, JsonNode? After);

        public sealed record ApplyResult(IReadOnlyList<string> Errors, IReadOnlyList<FieldChange> Changes, byte[]? Encoded)
        {
            public bool Validated => Errors.Count == 0;
        }

        /// <summary>クラスを引く(旧名も)。無ければ理由付きで null。</summary>
        public static ZnClass? ResolveClass(TypeRegistry registry, string typeName, out string error)
        {
            ZnClass? cls = ScriptDataTypes.ResolveClass(registry, typeName);
            error = cls == null
                ? $"the ScriptData class '{typeName}' is not in the script schema (is the game assembly built and the schema exported?)"
                : string.Empty;
            return cls;
        }

        public static IReadOnlyList<FieldInfo> Describe(TypeRegistry registry, ZnClass cls, byte[] values)
        {
            StructValue current = ScriptDataTypes.Decode(registry, cls, values);
            StructValue defaults = DefaultValues.ForClass(registry, cls);
            var result = new List<FieldInfo>();
            foreach (Property field in registry.GetAllFields(cls))
            {
                result.Add(new FieldInfo(
                    field.Name,
                    TypeName(registry, field.Type),
                    ToNode(defaults.Field(field.Name)),
                    ToNode(current.Field(field.Name)),
                    Meta(field, "ClampMin"), Meta(field, "ClampMax"),
                    field.Meta.TryGetValue("Units", out string? units) ? units : null,
                    Choices(registry, field.Type),
                    field.Type.IsResourceRef ? field.Type.ResourceTypeId.ToString() : null,
                    (field.Flags & PropertyFlags.ReadOnly) != 0));
            }
            return result;
        }

        /// <summary>1 項目(null = 全部を JSON オブジェクトで)。無い項目は null を返す(呼び出し側がエラーにする)。</summary>
        public static JsonNode? Get(TypeRegistry registry, ZnClass cls, byte[] values, string? fieldName, out bool found)
        {
            StructValue current = ScriptDataTypes.Decode(registry, cls, values);
            if (string.IsNullOrEmpty(fieldName))
            {
                found = true;
                var obj = new JsonObject();
                foreach (Property field in registry.GetAllFields(cls))
                {
                    obj[field.Name] = ToNode(current.Field(field.Name));
                }
                return obj;
            }
            Property? target = registry.GetAllFields(cls).FirstOrDefault(f => f.MatchesName(fieldName));
            found = target != null;
            return target == null ? null : ToNode(current.Field(target.Name));
        }

        /// <summary>
        /// 検証 → 変更の計算 → エンコード。Errors が空でないときは何も書かない(Encoded = null)。
        /// 検証: 未知の項目・型不一致・ClampMin/ClampMax の範囲・enum の名前・SubclassOf の候補・ReadOnly。
        /// </summary>
        public static ApplyResult Apply(TypeRegistry registry, ZnClass cls, byte[] values, JsonObject requested)
        {
            var errors = new List<string>();
            var changes = new List<FieldChange>();
            StructValue current = ScriptDataTypes.Decode(registry, cls, values);
            StructValue defaults = DefaultValues.ForClass(registry, cls); // 値が空の項目は既定値 = Describe と同じ見え方
            IReadOnlyList<Property> fields = registry.GetAllFields(cls);
            foreach (KeyValuePair<string, JsonNode?> entry in requested)
            {
                Property? field = fields.FirstOrDefault(f => f.MatchesName(entry.Key));
                if (field == null)
                {
                    errors.Add($"{entry.Key}: unknown field (known: {string.Join(", ", fields.Select(f => f.Name))})");
                    continue;
                }
                if ((field.Flags & PropertyFlags.ReadOnly) != 0)
                {
                    errors.Add($"{field.Name}: read-only");
                    continue;
                }
                PropertyValue? parsed = Parse(registry, field, entry.Value, errors);
                if (parsed == null)
                {
                    continue;
                }
                if (!CheckRange(field, parsed, errors))
                {
                    continue;
                }
                JsonNode? before = ToNode(current.Field(field.Name));
                before ??= ToNode(defaults.Field(field.Name)); // 値が空(未設定)= 既定値。Describe と同じ見え方 = 同じ値なら変更に数えない
                JsonNode? after = ToNode(parsed);
                if (!JsonNode.DeepEquals(before, after))
                {
                    changes.Add(new FieldChange(field.Name, before, after));
                }
                current.Fields[field.Name] = parsed;
            }
            byte[]? encoded = errors.Count == 0 ? ScriptDataTypes.Encode(registry, cls, current) : null;
            return new ApplyResult(errors, changes, encoded);
        }

        // ---- 内部 ----

        private static PropertyValue? Parse(TypeRegistry registry, Property field, JsonNode? node, List<string> errors)
        {
            ZnTypeRef type = field.Type;
            // enum は名前でも受ける(JSON は数値が正)。
            if (type.Kind == TypeKind.Enum && node is JsonValue v && v.TryGetValue(out string? enumName))
            {
                ZnEnum? e = type.EnumId is { } eid ? registry.FindEnum(eid) : null;
                ZnEnumEntry? entry = e?.Entries.FirstOrDefault(x => string.Equals(x.Name, enumName, StringComparison.Ordinal));
                if (entry == null)
                {
                    errors.Add($"{field.Name}: '{enumName}' is not a member of the enum (choices: {string.Join(", ", e?.Entries.Select(x => x.Name) ?? [])})");
                    return null;
                }
                return new EnumValue(entry.Value);
            }
            if (type.IsTypeReference && node is JsonValue tv && tv.TryGetValue(out string? typeName))
            {
                IReadOnlyList<ZnClass> candidates = TypeReferences.Candidates(registry, type.SubclassBaseName!);
                if (!string.IsNullOrEmpty(typeName) && candidates.All(c => c.Name != typeName))
                {
                    errors.Add($"{field.Name}: '{typeName}' is not a subclass of {type.SubclassBaseName} (choices: {string.Join(", ", candidates.Select(c => c.Name))})");
                    return null;
                }
                return new ScalarValue(typeName ?? string.Empty);
            }
            // 型の検査: bool には bool、数には数、文字列には文字列(Import は不一致を既定値で埋めるので、先に形を見る)。
            if (!ShapeMatches(type, node))
            {
                errors.Add($"{field.Name}: expected {TypeName(registry, type)}, got {Describe(node)}");
                return null;
            }
            PropertyValue? parsed = PropertyValueJson.Import(node?.ToJsonString() ?? "null", type, registry);
            if (parsed == null)
            {
                errors.Add($"{field.Name}: cannot convert {Describe(node)} to {TypeName(registry, type)}");
            }
            return parsed;
        }

        private static bool ShapeMatches(ZnTypeRef type, JsonNode? node)
        {
            System.Text.Json.JsonValueKind kind = node?.GetValueKind() ?? System.Text.Json.JsonValueKind.Null;
            return type.Kind switch
            {
                TypeKind.Bool => kind is System.Text.Json.JsonValueKind.True or System.Text.Json.JsonValueKind.False,
                TypeKind.Int or TypeKind.Float or TypeKind.Double or TypeKind.Enum => kind == System.Text.Json.JsonValueKind.Number,
                TypeKind.String or TypeKind.Name => kind == System.Text.Json.JsonValueKind.String,
                TypeKind.Struct => kind == System.Text.Json.JsonValueKind.Object,
                TypeKind.Array or TypeKind.Set => kind == System.Text.Json.JsonValueKind.Array,
                _ => true,
            };
        }

        private static bool CheckRange(Property field, PropertyValue value, List<string> errors)
        {
            if (value is not ScalarValue scalar || scalar.Boxed is string or bool)
            {
                return true;
            }
            // 整数の幅(Int32 など)に入らない値は弾く(ランタイムは下位バイトだけ写すので黙って化ける)。
            if (field.Type.TryGetIntegerRange(out long intMin, out long intMax) && scalar.Boxed is long or int
                && (scalar.AsInt() < intMin || scalar.AsInt() > intMax))
            {
                errors.Add($"{field.Name}: {scalar.AsInt().ToString(CultureInfo.InvariantCulture)} is out of the {field.Type.IntegerType} range ({intMin.ToString(CultureInfo.InvariantCulture)}..{intMax.ToString(CultureInfo.InvariantCulture)})");
                return false;
            }
            double v = scalar.AsDouble();
            double? min = Meta(field, "ClampMin");
            double? max = Meta(field, "ClampMax");
            if (min is { } lo && v < lo)
            {
                errors.Add($"{field.Name}: {v.ToString(CultureInfo.InvariantCulture)} is below the minimum {lo.ToString(CultureInfo.InvariantCulture)}");
                return false;
            }
            if (max is { } hi && v > hi)
            {
                errors.Add($"{field.Name}: {v.ToString(CultureInfo.InvariantCulture)} is above the maximum {hi.ToString(CultureInfo.InvariantCulture)}");
                return false;
            }
            return true;
        }

        private static double? Meta(Property field, string key) =>
            field.Meta.TryGetValue(key, out string? text) && double.TryParse(text, NumberStyles.Float, CultureInfo.InvariantCulture, out double d) ? d : null;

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

        private static JsonNode? ToNode(PropertyValue? value)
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

        private static string Describe(JsonNode? node) => node == null ? "null" : node.GetValueKind().ToString().ToLowerInvariant();
    }
}
