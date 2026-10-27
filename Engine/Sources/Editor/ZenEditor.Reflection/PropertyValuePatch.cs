using System;
using System.Collections.Generic;
using System.Globalization;
using System.Linq;
using System.Text.Json;
using System.Text.Json.Nodes;

namespace ZenEditor.Reflection
{
    /// <summary>
    /// JSON オブジェクトを <see cref="StructValue"/> へ**部分的に**当てる(外部からコンポーネントの値を書く op = <c>scene.set</c> 用)。
    ///
    /// <para>
    /// <see cref="PropertyValueJson.Import"/> は貼り付け向けに寛容で、型の合わない値や書かれていないフィールドを黙って既定値で埋める。
    /// 外から値を書く経路でそれをすると、指定していないフィールドが 0 に戻る・綴りの誤りが成功に見える。ここは厳密にする:
    /// </para>
    /// <list type="bullet">
    ///   <item>書かれたフィールドだけを変える。構造体に JSON オブジェクトを書くと中へ再帰し、書かれていないサブフィールドは今の値のまま。</item>
    ///   <item>知らない名前・型の合わない値・null・範囲外(ClampMin/ClampMax)・読み取り専用はエラー。enum は名前でも数でも受ける。</item>
    ///   <item>配列は丸ごと置き換える(要素が構造体なら、要素ごとに書かれていないフィールドは既定値)。</item>
    ///   <item>アセット参照は GUID 文字列(空文字 = 未設定)、シーンのオブジェクト参照は <see cref="SceneObjectRef"/> の文字列。
    ///   <see cref="IReferenceForms"/> を渡せば、アセット = <c>{"path": "/Game/…"}</c>、エンティティ = <c>{"id": n}</c> / <c>{"name": "…"}</c> も受けて
    ///   その形へ直す(Operations.md §6f.2)。Map / オブジェクト型は受けない。</item>
    /// </list>
    /// <para>
    /// エラーがあっても途中まで <paramref name="target"/> を書き換えるので、呼び出し側は**複製に当てて**、成功したときだけ採用する。
    /// </para>
    /// </summary>
    public static class PropertyValuePatch
    {
        /// <summary>1 つの葉の変更。<see cref="Path"/> は "a.b"(配列の中は "a[2]")。値は <see cref="PropertyValueJson"/> と同じ表現。</summary>
        public sealed record FieldChange(string Path, JsonNode? Before, JsonNode? After);

        public sealed record Result(IReadOnlyList<string> Errors, IReadOnlyList<FieldChange> Changes)
        {
            public bool Validated => Errors.Count == 0;
        }

        /// <summary>
        /// 値の中の参照の「受ける形」を今の形へ直す口。無ければ参照は今の形(GUID 文字列 / <see cref="SceneObjectRef"/> の文字列)だけ受ける。
        /// 解決できないときは null を返す(呼び出し側がその旨のエラーにする)。
        /// </summary>
        public interface IReferenceForms
        {
            /// <summary><c>{"path": …}</c> → アセット id(GUID 文字列)。索引に無ければ null。</summary>
            string? ResolveAssetPath(string virtualPath);

            /// <summary><c>{"id": n}</c> → そのエンティティがこの文書にあれば <see cref="SceneObjectRef"/> の文字列。</summary>
            string? ResolveEntityId(long id);

            /// <summary><c>{"name": …}</c> → 1 件に解決できれば <see cref="SceneObjectRef"/> の文字列。無い・複数なら null と理由。</summary>
            string? ResolveEntityName(string name, out string problem);
        }

        /// <summary><paramref name="patch"/> を <paramref name="target"/>(フィールド定義 = <paramref name="fields"/>)へ当てる。</summary>
        public static Result Apply(TypeRegistry registry, IReadOnlyList<Property> fields, StructValue target, JsonObject patch, IReferenceForms? references = null)
        {
            var errors = new List<string>();
            var changes = new List<FieldChange>();
            ApplyStruct(registry, fields, target, patch, string.Empty, references, errors, changes);
            return new Result(errors, changes);
        }

        private static void ApplyStruct(TypeRegistry registry, IReadOnlyList<Property> fields, StructValue target, JsonObject patch,
            string prefix, IReferenceForms? references, List<string> errors, List<FieldChange> changes)
        {
            foreach (KeyValuePair<string, JsonNode?> entry in patch)
            {
                Property? field = fields.FirstOrDefault(f => f.MatchesName(entry.Key));
                string path = prefix + (field?.Name ?? entry.Key);
                if (field == null)
                {
                    errors.Add($"{path}: unknown field (known: {string.Join(", ", fields.Select(f => f.Name))})");
                    continue;
                }
                // 詳細パネルが編集させないもの(ReadOnly・EditConst)は op でも書かせない。
                if (field.HasFlag(PropertyFlags.ReadOnly) || field.HasFlag(PropertyFlags.EditConst))
                {
                    errors.Add($"{path}: read-only");
                    continue;
                }

                // 構造体へオブジェクト = 中へ再帰(書かれていないサブフィールドは今の値のまま)。
                if (field.Type.Kind == TypeKind.Struct && entry.Value is JsonObject nested)
                {
                    if (StructFields(registry, field.Type) is not { } nestedFields)
                    {
                        errors.Add($"{path}: the struct type '{field.Type.StructId?.Value}' is not in the schema");
                        continue;
                    }
                    if (target.Field(field.Name) is not StructValue current)
                    {
                        current = DefaultValues.ForType(registry, field.Type) as StructValue ?? new StructValue();
                        target.Fields[field.Name] = current;
                    }
                    ApplyStruct(registry, nestedFields, current, nested, path + ".", references, errors, changes);
                    continue;
                }

                PropertyValue? parsed = Convert(registry, field, field.Type, entry.Value, path, references, errors);
                if (parsed == null || !CheckRange(field, parsed, path, errors))
                {
                    continue;
                }
                JsonNode? before = ToNode(target.Field(field.Name));
                JsonNode? after = ToNode(parsed);
                if (!JsonNode.DeepEquals(before, after))
                {
                    changes.Add(new FieldChange(path, before, after));
                }
                target.Fields[field.Name] = parsed;
            }
        }

        // field = 葉の宣言(配列の要素ではその配列のフィールド)。CLR のアセット参照は型アダプタが文字列 + Meta["AssetType"] で表すので、宣言で見分ける。
        private static PropertyValue? Convert(TypeRegistry registry, Property field, ZnTypeRef type, JsonNode? node, string path,
            IReferenceForms? references, List<string> errors)
        {
            JsonValueKind kind = node?.GetValueKind() ?? JsonValueKind.Null;
            if (kind == JsonValueKind.Null)
            {
                errors.Add($"{path}: null is not allowed (expected {Describe(type)})");
                return null;
            }

            if (type.IsTypeReference)
            {
                if (kind != JsonValueKind.String)
                {
                    return Mismatch(type, kind, path, errors);
                }
                string typeName = node!.GetValue<string>();
                IReadOnlyList<ZnClass> candidates = TypeReferences.Candidates(registry, type.SubclassBaseName!);
                if (typeName.Length > 0 && candidates.All(c => c.Name != typeName))
                {
                    errors.Add($"{path}: '{typeName}' is not a subclass of {type.SubclassBaseName} (choices: {string.Join(", ", candidates.Select(c => c.Name))})");
                    return null;
                }
                return new ScalarValue(typeName);
            }

            switch (type.Kind)
            {
                case TypeKind.Bool:
                    return kind is JsonValueKind.True or JsonValueKind.False ? new ScalarValue(kind == JsonValueKind.True) : Mismatch(type, kind, path, errors);

                case TypeKind.Int:
                {
                    if (kind != JsonValueKind.Number)
                    {
                        return Mismatch(type, kind, path, errors);
                    }
                    // 整数の字面はそのまま long で読む(double を経由すると 2^53 を超える値の下位が黙って落ちる)。
                    long integer;
                    if (node is JsonValue exact && exact.TryGetValue(out long literal))
                    {
                        integer = literal;
                    }
                    else if (type.IntegerType == IntegerType.UInt64 && node is JsonValue unsigned
                        && unsigned.TryGetValue(out ulong unsignedLiteral))
                    {
                        integer = unchecked((long)unsignedLiteral); // UInt64 は long のビットパターンで持つ
                    }
                    else if (!IntegerText.TryParse(node!.ToJsonString(), type.IntegerType, out integer))
                    {
                        // 1.0 / 1e3 のような整数値の字面は受ける(double を経由せずに読むので、2^53 を超えても丸まらない)。
                        errors.Add($"{path}: expected an integer, got {node.ToJsonString()}");
                        return null;
                    }
                    // フィールドの幅(UInt8 など)に入らない値は弾く(ランタイムは下位バイトだけ写すので黙って化ける)。
                    if (type.TryGetIntegerRange(out long min, out long max) && (integer < min || integer > max))
                    {
                        errors.Add($"{path}: {integer.ToString(CultureInfo.InvariantCulture)} is out of the {type.IntegerType} range ({min.ToString(CultureInfo.InvariantCulture)}..{max.ToString(CultureInfo.InvariantCulture)})");
                        return null;
                    }
                    return new ScalarValue(integer);
                }

                case TypeKind.Float:
                {
                    if (kind != JsonValueKind.Number)
                    {
                        return Mismatch(type, kind, path, errors);
                    }
                    float f = (float)node!.GetValue<double>();
                    if (!float.IsFinite(f))
                    {
                        errors.Add($"{path}: {node.ToJsonString()} is out of the float range");
                        return null;
                    }
                    return new ScalarValue(f);
                }

                case TypeKind.Double:
                    return kind == JsonValueKind.Number ? new ScalarValue(node!.GetValue<double>()) : Mismatch(type, kind, path, errors);

                case TypeKind.String:
                case TypeKind.Name:
                {
                    if (kind == JsonValueKind.Object)
                    {
                        return ConvertReferenceForm(field, type, (JsonObject)node!, path, references, errors);
                    }
                    if (kind != JsonValueKind.String)
                    {
                        return Mismatch(type, kind, path, errors);
                    }
                    string text = node!.GetValue<string>();
                    // CLR のアセット参照(型アダプタ = 文字列 + Meta["AssetType"])と Guid(Meta["Format"] = guid)は、書き戻しが不正な文字列を
                    // 黙って Empty にするので、ここで GUID の形を検査する。
                    if ((type.IsResourceRef || field.Meta.ContainsKey("AssetType")) && text.Length > 0 && !Guid.TryParse(text, out _))
                    {
                        errors.Add($"{path}: expected an asset id (GUID string, or \"\" for none), got '{text}'");
                        return null;
                    }
                    if (field.Meta.TryGetValue("Format", out string? format) && format == "guid" && !Guid.TryParse(text, out _))
                    {
                        errors.Add($"{path}: expected a GUID string, got '{text}'");
                        return null;
                    }
                    if (type.ObjectRef != ObjectRefKind.None && text.Length > 0 && !SceneObjectRef.TryParse(text, out _))
                    {
                        errors.Add($"{path}: '{text}' is not a scene object reference");
                        return null;
                    }
                    return new ScalarValue(text);
                }

                case TypeKind.Enum:
                    return ConvertEnum(registry, type, node!, kind, path, errors);

                case TypeKind.Struct:
                {
                    if (kind != JsonValueKind.Object)
                    {
                        return Mismatch(type, kind, path, errors);
                    }
                    if (StructFields(registry, type) is not { } fields)
                    {
                        errors.Add($"{path}: the struct type '{type.StructId?.Value}' is not in the schema");
                        return null;
                    }
                    // 新しい値(配列の要素など)は既定値から始める。
                    var value = DefaultValues.ForType(registry, type) as StructValue ?? new StructValue();
                    int before = errors.Count;
                    ApplyStruct(registry, fields, value, (JsonObject)node!, path + ".", references, errors, new List<FieldChange>());
                    return errors.Count == before ? value : null;
                }

                case TypeKind.Array:
                case TypeKind.Set:
                {
                    if (kind != JsonValueKind.Array || type.Element is not { } element)
                    {
                        return Mismatch(type, kind, path, errors);
                    }
                    var array = new ArrayValue();
                    var items = (JsonArray)node!;
                    int before = errors.Count;
                    for (int i = 0; i < items.Count; i++)
                    {
                        if (Convert(registry, field, element, items[i], $"{path}[{i}]", references, errors) is { } item)
                        {
                            array.Items.Add(item);
                        }
                    }
                    return errors.Count == before ? array : null;
                }

                default:
                    errors.Add($"{path}: values of type {Describe(type)} cannot be set from JSON");
                    return null;
            }
        }

        // 参照の「受ける形」(Operations.md §6f.2): アセット参照 = {"path": …}、エンティティ参照 = {"id": n} / {"name": …}。
        private static PropertyValue? ConvertReferenceForm(Property field, ZnTypeRef type, JsonObject form, string path, IReferenceForms? references, List<string> errors)
        {
            bool assetRef = type.IsResourceRef || field.Meta.ContainsKey("AssetType");
            if (assetRef)
            {
                if (form.Count != 1 || form["path"] is not JsonValue pathValue || !pathValue.TryGetValue(out string? virtualPath))
                {
                    errors.Add($"{path}: expected an asset id (GUID string) or {{\"path\": \"/Game/…\"}}, got {form.ToJsonString()}");
                    return null;
                }
                if (references == null)
                {
                    errors.Add($"{path}: {{\"path\": …}} cannot be resolved here (pass the asset id)");
                    return null;
                }
                if (references.ResolveAssetPath(virtualPath) is not { } id)
                {
                    errors.Add($"{path}: no asset at '{virtualPath}'");
                    return null;
                }
                return new ScalarValue(id);
            }
            if (type.ObjectRef == ObjectRefKind.Entity)
            {
                if (references == null)
                {
                    errors.Add($"{path}: {{\"id\": …}} / {{\"name\": …}} cannot be resolved here (pass the scene object reference)");
                    return null;
                }
                if (form.Count == 1 && form["id"] is JsonValue idValue && idValue.TryGetValue(out long id))
                {
                    if (references.ResolveEntityId(id) is not { } byId)
                    {
                        errors.Add($"{path}: no entity e{id.ToString(CultureInfo.InvariantCulture)} in this document");
                        return null;
                    }
                    return new ScalarValue(byId);
                }
                if (form.Count == 1 && form["name"] is JsonValue nameValue && nameValue.TryGetValue(out string? name))
                {
                    if (references.ResolveEntityName(name, out string problem) is not { } byName)
                    {
                        errors.Add($"{path}: {problem}");
                        return null;
                    }
                    return new ScalarValue(byName);
                }
                errors.Add($"{path}: expected a scene object reference, {{\"id\": n}} or {{\"name\": \"…\"}}, got {form.ToJsonString()}");
                return null;
            }
            return Mismatch(type, JsonValueKind.Object, path, errors);
        }

        private static PropertyValue? ConvertEnum(TypeRegistry registry, ZnTypeRef type, JsonNode node, JsonValueKind kind, string path, List<string> errors)
        {
            ZnEnum? definition = type.EnumId is { } id ? registry.FindEnum(id) : null;
            string choices = string.Join(", ", definition?.Entries.Select(e => e.Name) ?? []);
            if (kind == JsonValueKind.String)
            {
                string name = node.GetValue<string>();
                ZnEnumEntry? entry = definition?.Entries.FirstOrDefault(e => string.Equals(e.Name, name, StringComparison.Ordinal));
                if (entry == null)
                {
                    errors.Add($"{path}: '{name}' is not a member of the enum (choices: {choices})");
                    return null;
                }
                return new EnumValue(entry.Value);
            }
            if (kind != JsonValueKind.Number)
            {
                return Mismatch(type, kind, path, errors);
            }
            double d = node.GetValue<double>();
            if (d != Math.Floor(d))
            {
                errors.Add($"{path}: expected an enum member name or integer, got {d.ToString(CultureInfo.InvariantCulture)}");
                return null;
            }
            long value = (long)d;
            // フラグ enum は組み合わせの値を取るので、項目との一致は見ない。
            if (definition != null && !definition.IsFlags && definition.FindByValue(value) == null)
            {
                errors.Add($"{path}: {value} is not a member of the enum (choices: {choices})");
                return null;
            }
            return new EnumValue(value);
        }

        private static IReadOnlyList<Property>? StructFields(TypeRegistry registry, ZnTypeRef type) =>
            type.StructId is { } id && registry.FindStruct(id) is { } definition ? definition.Fields : null;

        private static bool CheckRange(Property field, PropertyValue value, string path, List<string> errors)
        {
            if (value is not ScalarValue scalar || scalar.Boxed is string or bool or null)
            {
                return true;
            }
            double v = scalar.AsDouble();
            if (field.TryGetMetaFloat("ClampMin", out double min) && v < min)
            {
                errors.Add($"{path}: {v.ToString(CultureInfo.InvariantCulture)} is below the minimum {min.ToString(CultureInfo.InvariantCulture)}");
                return false;
            }
            if (field.TryGetMetaFloat("ClampMax", out double max) && v > max)
            {
                errors.Add($"{path}: {v.ToString(CultureInfo.InvariantCulture)} is above the maximum {max.ToString(CultureInfo.InvariantCulture)}");
                return false;
            }
            return true;
        }

        private static PropertyValue? Mismatch(ZnTypeRef type, JsonValueKind kind, string path, List<string> errors)
        {
            errors.Add($"{path}: expected {Describe(type)}, got {kind.ToString().ToLowerInvariant()}");
            return null;
        }

        private static string Describe(ZnTypeRef type)
        {
            if (type.IsResourceRef)
            {
                return "an asset id (GUID string)";
            }
            if (type.IsTypeReference)
            {
                return "a type name (subclass of " + type.SubclassBaseName + ")";
            }
            return type.Kind switch
            {
                TypeKind.Bool => "true/false",
                TypeKind.Int => "an integer",
                TypeKind.Float or TypeKind.Double => "a number",
                TypeKind.String or TypeKind.Name => "a string",
                TypeKind.Enum => "an enum member name or integer (" + type.EnumId?.Value + ")",
                TypeKind.Struct => "an object (" + type.StructId?.Value + ")",
                TypeKind.Array or TypeKind.Set => "an array",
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
            catch (JsonException)
            {
                return null;
            }
        }
    }
}
