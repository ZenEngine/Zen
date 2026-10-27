using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Text.Json;

namespace ZenEditor.Reflection.Schema
{
    /// <summary>
    /// C++ ランタイムが <c>--run=SchemaDump</c> で出力する <c>reflection.schema.json</c> を読み、
    /// エディタの <see cref="TypeRegistry"/> を構築する。
    ///
    /// 方針(エディタは動的型でコンポーネントを扱う): record は「継承に参加する型」=<see cref="ZnClass"/>、
    /// それ以外の値型(Vector3f/Quaternion 等)=<see cref="ZnStruct"/>、enum=<see cref="ZnEnum"/> に分類する。
    /// 型ごとの C# クラスは生成しない(スキーマ駆動)。
    /// </summary>
    public static class ReflectionSchemaLoader
    {
        public static TypeRegistry LoadFromFile(string path) => LoadFromJson(File.ReadAllText(path));

        /// <summary>
        /// 主スキーマ(C++ SchemaDump)に**任意のオーバーレイ**(C# スクリプト型スキーマ等)をマージして読む。
        /// オーバーレイは同一 JSON v1 形式で、型は単純連結(名前重複は想定しない=スクリプト型は
        /// 完全名 "Game.Rotator" 形式で C++ 型と衝突しない)。無い/壊れているオーバーレイは無視する。
        /// </summary>
        public static TypeRegistry LoadFromFileWithOverlay(string path, string? overlayPath)
        {
            (string version, List<ZnType> types) = ParseJson(File.ReadAllText(path));
            if (overlayPath != null && File.Exists(overlayPath))
            {
                try
                {
                    (_, List<ZnType> overlay) = ParseJson(File.ReadAllText(overlayPath));
                    types.AddRange(overlay);
                }
                catch
                {
                    // スクリプトスキーマは任意(壊れていてもエディタは C++ 型だけで起動する)。
                }
            }
            return new TypeRegistry(version, types);
        }

        /// <summary>ファイルが無い/壊れている場合は false を返す(エディタはモックへフォールバックして起動を継続)。</summary>
        public static bool TryLoadFromFile(string path, out TypeRegistry registry)
        {
            try
            {
                if (File.Exists(path))
                {
                    registry = LoadFromFile(path);
                    return true;
                }
            }
            catch
            {
                // 握りつぶしてフォールバックさせる。
            }
            registry = null!;
            return false;
        }

        public static TypeRegistry LoadFromJson(string json)
        {
            (string version, List<ZnType> types) = ParseJson(json);
            return new TypeRegistry(version, types);
        }

        /// <summary>schema JSON から型リストだけを読む(TypeRegistry.ApplyOverlay 用のライブ更新経路)。</summary>
        public static IReadOnlyList<ZnType> ParseTypes(string json) => ParseJson(json).Types;

        private static (string Version, List<ZnType> Types) ParseJson(string json)
        {
            using JsonDocument doc = JsonDocument.Parse(json);
            JsonElement root = doc.RootElement;
            string version = root.TryGetProperty("schemaVersion", out JsonElement v)
                ? $"schema-{v.GetRawText()}"
                : "schema";

            JsonElement typesEl = root.GetProperty("types");

            // 継承に参加する record 名(super を持つ / 誰かの super)を集めて class/struct を分類する。
            var inInheritance = new HashSet<string>(StringComparer.Ordinal);
            foreach (JsonElement t in typesEl.EnumerateArray())
            {
                if (Category(t) == "record" && t.TryGetProperty("super", out JsonElement sup))
                {
                    inInheritance.Add(t.GetProperty("name").GetString()!);
                    inInheritance.Add(sup.GetString()!);
                }
                // super を持たない階層の根(型参照の候補階層)。派生が無くても class として読む。
                else if (Category(t) == "record" && t.TryGetProperty("isClass", out JsonElement isClass)
                    && isClass.ValueKind == JsonValueKind.True)
                {
                    inInheritance.Add(t.GetProperty("name").GetString()!);
                }
            }

            // record 名 → JSON(struct 既定のサブフィールドを schema の型で読むための索引)。
            var records = new Dictionary<string, JsonElement>(StringComparer.Ordinal);
            foreach (JsonElement t in typesEl.EnumerateArray())
            {
                if (Category(t) == "record")
                {
                    records[t.GetProperty("name").GetString()!] = t;
                }
            }

            var types = new List<ZnType>();
            foreach (JsonElement t in typesEl.EnumerateArray())
            {
                string name = t.GetProperty("name").GetString()!;
                if (Category(t) == "enum")
                {
                    types.Add(BuildEnum(name, t));
                }
                else if (inInheritance.Contains(name))
                {
                    types.Add(BuildClass(name, t, records));
                }
                else
                {
                    types.Add(BuildStruct(name, t, records));
                }
            }

            return (version, types);
        }

        private static string Category(JsonElement t) =>
            t.TryGetProperty("category", out JsonElement c) ? c.GetString() ?? "record" : "record";

        private static ZnEnum BuildEnum(string name, JsonElement t)
        {
            var entries = new List<ZnEnumEntry>();
            if (t.TryGetProperty("values", out JsonElement values))
            {
                foreach (JsonElement e in values.EnumerateArray())
                {
                    entries.Add(new ZnEnumEntry
                    {
                        Name = e.GetProperty("name").GetString()!,
                        Value = ReadLong(e.GetProperty("value")),
                    });
                }
            }
            return new ZnEnum { Id = name, Name = name, Entries = entries };
        }

        private static ZnClass BuildClass(string name, JsonElement t, IReadOnlyDictionary<string, JsonElement> records)
        {
            TypeId? baseId = t.TryGetProperty("super", out JsonElement sup)
                ? new TypeId(sup.GetString()!)
                : (TypeId?)null; // 型を TypeId? に固定する(string からの暗黙変換で null が TypeId(null) に化けるのを防ぐ)
            IReadOnlyList<string> requires = Array.Empty<string>();
            if (t.TryGetProperty("requires", out JsonElement requiresJson))
            {
                var list = new List<string>();
                foreach (JsonElement required in requiresJson.EnumerateArray())
                {
                    if (required.GetString() is { Length: > 0 } requiredName)
                    {
                        list.Add(requiredName);
                    }
                }
                requires = list;
            }
            return new ZnClass
            {
                Id = name, Name = name, BaseId = baseId, Fields = BuildFields(t, records), Requires = requires,
                DisallowMultiple = t.TryGetProperty("disallowMultiple", out JsonElement disallow) && disallow.ValueKind == JsonValueKind.True,
                Constructible = !(t.TryGetProperty("constructible", out JsonElement constructible) && constructible.ValueKind == JsonValueKind.False),
                AddComponentMenu = t.TryGetProperty("addComponentMenu", out JsonElement menu) && menu.GetString() is { Length: > 0 } menuPath ? menuPath : null,
                InheritedDefaults = BuildFields(t, records, "inheritedDefaults"),
                FormerNames = ReadStrings(t, "formerNames"),
                CreateMenu = t.TryGetProperty("createMenu", out JsonElement createMenu) && createMenu.GetString() is { Length: > 0 } createPath
                    ? createPath : null,
            };
        }

        private static IReadOnlyList<string> ReadStrings(JsonElement t, string propertyName)
        {
            if (!t.TryGetProperty(propertyName, out JsonElement array) || array.ValueKind != JsonValueKind.Array)
            {
                return Array.Empty<string>();
            }
            var list = new List<string>();
            foreach (JsonElement item in array.EnumerateArray())
            {
                if (item.GetString() is { Length: > 0 } value)
                {
                    list.Add(value);
                }
            }
            return list;
        }

        private static ZnStruct BuildStruct(string name, JsonElement t, IReadOnlyDictionary<string, JsonElement> records) =>
            new() { Id = name, Name = name, Fields = BuildFields(t, records) };

        private static IReadOnlyList<Property> BuildFields(
            JsonElement t, IReadOnlyDictionary<string, JsonElement> records, string propertyName = "fields")
        {
            var fields = new List<Property>();
            if (t.TryGetProperty(propertyName, out JsonElement fieldsEl))
            {
                foreach (JsonElement f in fieldsEl.EnumerateArray())
                {
                    ZnTypeRef fieldType = ReadFieldType(f);
                    fields.Add(new Property
                    {
                        Name = f.GetProperty("name").GetString()!,
                        Type = fieldType,
                        Flags = ReadFlags(f),
                        Meta = ReadMeta(f),
                        Default = ReadDefault(f, fieldType, records),
                        Aliases = ReadAliases(f),
                    });
                }
            }
            return fields;
        }

        private static IReadOnlyDictionary<string, string> ReadMeta(JsonElement f)
        {
            // ResourceRef の型制約(resourceTypeId)は Meta ではなく ZnTypeRef.ResourceTypeId が運ぶ
            // (配列要素にも型として自然に伝播するため)。
            var meta = new Dictionary<string, string>(StringComparer.Ordinal);
            // 編集条件(ZNPROPERTY(EditCondition = 同じ型の bool フィールド名)→ SchemaDump "editCondition")。
            if (f.TryGetProperty("editCondition", out JsonElement editCondition) && editCondition.GetString() is { Length: > 0 } condition)
            {
                meta[Property.EditConditionMeta] = condition;
            }
            // エディタ向けの属性(ZNPROPERTY(ColorGradingMode = Gain) など → SchemaDump "meta": { キー: 値 })。
            if (f.TryGetProperty("meta", out JsonElement editorMeta) && editorMeta.ValueKind == JsonValueKind.Object)
            {
                foreach (JsonProperty entry in editorMeta.EnumerateObject())
                {
                    if (entry.Value.ValueKind == JsonValueKind.String && entry.Value.GetString() is { } value)
                    {
                        meta[entry.Name] = value;
                    }
                }
            }
            return meta;
        }

        // リネームの読み互換 alias(SchemaDump が ZNPROPERTY(Alias = 旧名) から出力)。無ければ空。
        private static IReadOnlyList<string> ReadAliases(JsonElement f)
        {
            if (!f.TryGetProperty("aliases", out JsonElement aliasesEl))
            {
                return Array.Empty<string>();
            }
            var aliases = new List<string>();
            foreach (JsonElement a in aliasesEl.EnumerateArray())
            {
                if (a.GetString() is { Length: > 0 } alias)
                {
                    aliases.Add(alias);
                }
            }
            return aliases;
        }

        private static PropertyFlags ReadFlags(JsonElement f)
        {
            var flags = PropertyFlags.None;
            if (f.TryGetProperty("flags", out JsonElement flagsEl))
            {
                foreach (JsonElement fl in flagsEl.EnumerateArray())
                {
                    switch (fl.GetString())
                    {
                        case "Transient": flags |= PropertyFlags.Transient; break;
                        case "Keyable": flags |= PropertyFlags.Keyable; break;
                        case "InlineEditConditionToggle": flags |= PropertyFlags.InlineEditConditionToggle; break;
                        case "FullMipResidency": flags |= PropertyFlags.FullMipResidency; break;
                        case "FixedSlots": flags |= PropertyFlags.FixedSlots; break;
                    }
                }
            }
            return flags;
        }

        // フィールドの "default"(SchemaDump が C++ 初期化子から出力)を PropertyValue へ。無ければ null。
        private static PropertyValue? ReadDefault(
            JsonElement f, ZnTypeRef type, IReadOnlyDictionary<string, JsonElement> records) =>
            f.TryGetProperty("default", out JsonElement d) ? BuildDefault(d, type, records) : null;

        private static PropertyValue BuildDefault(
            JsonElement d, ZnTypeRef type, IReadOnlyDictionary<string, JsonElement> records) => type.Kind switch
        {
            TypeKind.Bool => new ScalarValue(d.ValueKind == JsonValueKind.True),
            TypeKind.Int => new ScalarValue(ReadIntegerDefault(d, type)),
            TypeKind.Float => new ScalarValue(d.TryGetSingle(out float fv) ? fv : 0f),
            TypeKind.Double => new ScalarValue(d.TryGetDouble(out double dv) ? dv : 0d),
            TypeKind.Enum => new EnumValue(d.TryGetInt64(out long e) ? e : 0L),
            TypeKind.String or TypeKind.Name => new ScalarValue(d.ValueKind == JsonValueKind.String ? d.GetString() ?? string.Empty : string.Empty),
            TypeKind.Struct => BuildStructDefault(d, type.StructId?.Value, records),
            TypeKind.Array when type.Element is { } element => BuildArrayDefault(d, element, records),
            _ => new ScalarValue(null),
        };

        // 整数の既定。UInt64 は long のビットパターンで持つ(ZnTypeRef.TryGetIntegerRange)ので、long に入らない字面
        // (衝突の応答表の全 Block = 12297829382473034410 など)は ulong で読んでから写す。
        private static long ReadIntegerDefault(JsonElement d, ZnTypeRef type)
        {
            if (d.TryGetInt64(out long l))
            {
                return l;
            }
            return type.IntegerType == IntegerType.UInt64 && d.TryGetUInt64(out ulong u) ? unchecked((long)u) : 0L;
        }

        // 配列既定(SchemaDump は要素が scalar/enum/struct の配列だけ出す)。要素は要素型で読む。
        private static ArrayValue BuildArrayDefault(
            JsonElement d, ZnTypeRef element, IReadOnlyDictionary<string, JsonElement> records)
        {
            var array = new ArrayValue();
            if (d.ValueKind == JsonValueKind.Array)
            {
                foreach (JsonElement item in d.EnumerateArray())
                {
                    array.Items.Add(BuildDefault(item, element, records));
                }
            }
            return array;
        }

        // struct 既定(JSON オブジェクト)。サブフィールドは struct の schema(records)の型で読む
        // = enum は EnumValue・整数は long・配列は ArrayValue になる。schema に居ない名前だけ JSON の種別から推定する
        // (実在する struct 既定=Vector/Color/Quaternion は全て float。codec は schema 型で読むので寛容)。
        private static StructValue BuildStructDefault(
            JsonElement obj, string? structName, IReadOnlyDictionary<string, JsonElement> records)
        {
            var sv = new StructValue();
            if (obj.ValueKind != JsonValueKind.Object)
            {
                return sv;
            }
            Dictionary<string, JsonElement>? fieldSchemas = null;
            if (structName != null && records.TryGetValue(structName, out JsonElement record)
                && record.TryGetProperty("fields", out JsonElement fieldsEl))
            {
                fieldSchemas = new Dictionary<string, JsonElement>(StringComparer.Ordinal);
                foreach (JsonElement f in fieldsEl.EnumerateArray())
                {
                    fieldSchemas[f.GetProperty("name").GetString()!] = f;
                }
            }
            foreach (JsonProperty p in obj.EnumerateObject())
            {
                if (fieldSchemas != null && fieldSchemas.TryGetValue(p.Name, out JsonElement fieldSchema))
                {
                    sv.Fields[p.Name] = BuildDefault(p.Value, ReadFieldType(fieldSchema), records);
                    continue;
                }
                sv.Fields[p.Name] = p.Value.ValueKind switch
                {
                    JsonValueKind.True or JsonValueKind.False => new ScalarValue(p.Value.GetBoolean()),
                    JsonValueKind.Number => new ScalarValue(p.Value.GetDouble()),
                    JsonValueKind.Object => BuildStructDefault(p.Value, null, records),
                    _ => new ScalarValue(null),
                };
            }
            return sv;
        }

        private static ZnTypeRef ReadFieldType(JsonElement f)
        {
            string kind = f.GetProperty("kind").GetString()!;
            if (kind == "Vector")
            {
                // 要素はフィールド自身と同じ型記述(kind/type/resourceTypeId)を持つ(C++ ReflectedTypeDesc と同形)。
                ZnTypeRef element = f.TryGetProperty("element", out JsonElement el)
                    ? MapType(el)
                    : ZnTypeRef.String;
                return ZnTypeRef.Array(element);
            }
            return MapType(f);
        }

        private static string? TypeName(JsonElement e) =>
            e.TryGetProperty("type", out JsonElement ty) ? ty.GetString() : null;

        private static AssetTypeId ResourceTypeId(JsonElement e) =>
            // schema.json は wire の u32(C++ SchemaDumpCommandlet が .value を出す)。ここで強型へ読み替える。
            e.TryGetProperty("resourceTypeId", out JsonElement rid) && rid.TryGetUInt32(out uint id)
                ? new AssetTypeId(id)
                : AssetTypeId.None;

        /// <summary>型記述ノード(フィールド or 配列要素)を ZnTypeRef へ写す。</summary>
        private static ZnTypeRef MapType(JsonElement e) => e.GetProperty("kind").GetString()! switch
        {
            "Bool" => ZnTypeRef.Bool,
            // 整数は幅と符号を残す(ランタイムは下位バイトを写すだけ = 範囲外は黙って化ける。エディタが書く前に範囲を見る)。
            "Int8" => ZnTypeRef.Integer(IntegerType.Int8),
            "UInt8" => ZnTypeRef.Integer(IntegerType.UInt8),
            "Int16" => ZnTypeRef.Integer(IntegerType.Int16),
            "UInt16" => ZnTypeRef.Integer(IntegerType.UInt16),
            "Int32" => ZnTypeRef.Integer(IntegerType.Int32),
            "UInt32" => ZnTypeRef.Integer(IntegerType.UInt32),
            "Int64" => ZnTypeRef.Integer(IntegerType.Int64),
            "UInt64" => ZnTypeRef.Integer(IntegerType.UInt64),
            "Float" => ZnTypeRef.Float,
            "Double" => ZnTypeRef.Double,
            "String" => ZnTypeRef.String,
            "Struct" => ZnTypeRef.Struct(TypeName(e) ?? string.Empty),
            "Enum" => ZnTypeRef.Enum(TypeName(e) ?? string.Empty),
            // アセット参照: 値=Guid 文字列。型制約(参照先の kTypeId)は ZnTypeRef.ResourceTypeId が運ぶ。
            "ResourceRef" => ZnTypeRef.ResourceRef(ResourceTypeId(e)),
            // オブジェクト参照: 値 = SceneObjectRef の文字列。コンポーネント参照の型制約は componentType が運ぶ。
            "EntityRef" => ZnTypeRef.EntityRef,
            "ComponentRef" => ZnTypeRef.ComponentRef(
                e.TryGetProperty("componentType", out JsonElement ct) ? ct.GetString() : null),
            // 型参照: 値 = 型の正典名。型制約(この型の派生だけ)は baseType が運ぶ。
            "TypeRef" => ZnTypeRef.TypeReference(
                e.TryGetProperty("baseType", out JsonElement bt) ? bt.GetString() ?? string.Empty : string.Empty),
            _ => ZnTypeRef.String,
        };

        private static long ReadLong(JsonElement e) => e.ValueKind switch
        {
            JsonValueKind.Number => e.TryGetInt64(out long l) ? l : (long)e.GetDouble(),
            JsonValueKind.String => long.TryParse(e.GetString(), NumberStyles.Integer, CultureInfo.InvariantCulture, out long s) ? s : 0,
            _ => 0,
        };
    }
}
