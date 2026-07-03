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
                    types.Add(BuildClass(name, t));
                }
                else
                {
                    types.Add(BuildStruct(name, t));
                }
            }

            return new TypeRegistry(version, types);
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

        private static ZnClass BuildClass(string name, JsonElement t)
        {
            TypeId? baseId = t.TryGetProperty("super", out JsonElement sup)
                ? (TypeId)sup.GetString()!
                : null;
            return new ZnClass { Id = name, Name = name, BaseId = baseId, Fields = BuildFields(t) };
        }

        private static ZnStruct BuildStruct(string name, JsonElement t) =>
            new() { Id = name, Name = name, Fields = BuildFields(t) };

        private static IReadOnlyList<Property> BuildFields(JsonElement t)
        {
            var fields = new List<Property>();
            if (t.TryGetProperty("fields", out JsonElement fieldsEl))
            {
                foreach (JsonElement f in fieldsEl.EnumerateArray())
                {
                    fields.Add(new Property
                    {
                        Name = f.GetProperty("name").GetString()!,
                        Type = ReadFieldType(f),
                        Flags = ReadFlags(f),
                        Meta = ReadMeta(f),
                    });
                }
            }
            return fields;
        }

        private static IReadOnlyDictionary<string, string> ReadMeta(JsonElement f)
        {
            var meta = new Dictionary<string, string>(StringComparer.Ordinal);
            // ResourceRef(アセット参照)は参照先アセットの wire 型 ID を meta で運ぶ。詳細パネルのアセット
            // ピッカーが AssetTypeId → CLR 型へ解決して「選べるアセット型」を制約する(値は選択 Guid の文字列)。
            if (f.TryGetProperty("resourceTypeId", out JsonElement rid) && rid.TryGetUInt64(out ulong id))
            {
                meta["AssetTypeId"] = id.ToString(CultureInfo.InvariantCulture);
            }
            return meta;
        }

        private static PropertyFlags ReadFlags(JsonElement f)
        {
            var flags = PropertyFlags.None;
            if (f.TryGetProperty("flags", out JsonElement flagsEl))
            {
                foreach (JsonElement fl in flagsEl.EnumerateArray())
                {
                    if (fl.GetString() == "Transient")
                    {
                        flags |= PropertyFlags.Transient;
                    }
                }
            }
            return flags;
        }

        private static ZnTypeRef ReadFieldType(JsonElement f)
        {
            string kind = f.GetProperty("kind").GetString()!;
            if (kind == "Vector")
            {
                ZnTypeRef element = f.TryGetProperty("element", out JsonElement el)
                    ? MapType(el.GetProperty("kind").GetString()!, TypeName(el))
                    : ZnTypeRef.String;
                return ZnTypeRef.Array(element);
            }
            return MapType(kind, TypeName(f));
        }

        private static string? TypeName(JsonElement e) =>
            e.TryGetProperty("type", out JsonElement ty) ? ty.GetString() : null;

        private static ZnTypeRef MapType(string kind, string? typeName) => kind switch
        {
            "Bool" => ZnTypeRef.Bool,
            "Int8" or "UInt8" or "Int16" or "UInt16" or "Int32" or "UInt32" or "Int64" or "UInt64" => ZnTypeRef.Int,
            "Float" => ZnTypeRef.Float,
            "Double" => ZnTypeRef.Double,
            "String" => ZnTypeRef.String,
            "Struct" => ZnTypeRef.Struct(typeName ?? string.Empty),
            "Enum" => ZnTypeRef.Enum(typeName ?? string.Empty),
            "ResourceRef" => ZnTypeRef.String, // 値=Guid 文字列。型制約は Property.Meta["AssetTypeId"] 側で持つ。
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
