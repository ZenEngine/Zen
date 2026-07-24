using System;
using System.Collections.Generic;

namespace ZenEditor.SchemaGen;

/// <summary>
/// ZenHeaderTool が出力する <c>&lt;Module&gt;.schema.json</c> の読み取りモデル
/// (AssetSystemV2 §3: C++ 側が単一真実源。C# はこのファイル**のみ**に依存し、エンジン DLL には依存しない)。
/// v1 では enum ミラー生成に必要な範囲+型の骨格を持つ。product レイアウトは N5 で拡張。
/// </summary>
internal sealed class CppSchemaModule
{
    public const int SupportedFormatVersion = 1;

    public string Module = string.Empty;
    public List<CppSchemaType> Types = new();
    public List<CppSchemaEnum> Enums = new();
    public List<CppSchemaProduct> Products = new();

    /// <summary>既知形の schema.json をパースする。形式不一致は FormatException。</summary>
    public static CppSchemaModule Parse(string json)
    {
        var root = (Dictionary<string, object?>)MiniJson.Parse(json)!;
        long version = (long)root["schemaFormatVersion"]!;
        if (version != SupportedFormatVersion)
        {
            throw new FormatException(
                $"unsupported schemaFormatVersion {version} (generator supports {SupportedFormatVersion}); rebuild ZenHeaderTool and the editor together");
        }

        var module = new CppSchemaModule { Module = (string)root["module"]! };
        foreach (Dictionary<string, object?> type in Items(root, "types"))
        {
            var result = new CppSchemaType
            {
                Name = (string)type["name"]!,
                Kind = (string)type["kind"]!,
                Base = type.TryGetValue("base", out object? baseName) ? (string)baseName! : string.Empty,
                Header = (string)type["header"]!,
            };
            foreach (Dictionary<string, object?> property in Items(type, "properties"))
            {
                result.Properties.Add(new CppSchemaProperty
                {
                    Name = (string)property["name"]!,
                    FieldId = property.TryGetValue("fieldId", out object? fieldId) ? (long)fieldId! : null,
                });
            }
            module.Types.Add(result);
        }
        if (root.ContainsKey("products"))
        {
            foreach (Dictionary<string, object?> product in Items(root, "products"))
            {
                var result = new CppSchemaProduct
                {
                    Name = (string)product["name"]!,
                    Header = (string)product["header"]!,
                    Size = (int)(long)product["size"]!,
                    Align = (int)(long)product["align"]!,
                    Version = (uint)(long)product["version"]!,
                    TypeKey = product.TryGetValue("typeKey", out object? typeKey) ? (uint)(long)typeKey! : 0u,
                    CsWriter = product.TryGetValue("csWriter", out object? csWriter) && csWriter is true,
                    CsReader = product.TryGetValue("csReader", out object? csReader) && csReader is true,
                };
                foreach (Dictionary<string, object?> field in Items(product, "fields"))
                {
                    result.Fields.Add(new CppSchemaProductField
                    {
                        Name = (string)field["name"]!,
                        FieldId = (int)(long)field["fieldId"]!,
                        Type = (string)field["type"]!,
                        Offset = (int)(long)field["offset"]!,
                        Size = (int)(long)field["size"]!,
                        SpanElement = field.TryGetValue("spanElement", out object? element) ? (string?)element : null,
                    });
                }
                module.Products.Add(result);
            }
        }
        foreach (Dictionary<string, object?> enumType in Items(root, "enums"))
        {
            var result = new CppSchemaEnum
            {
                Name = (string)enumType["name"]!,
                Header = (string)enumType["header"]!,
            };
            foreach (Dictionary<string, object?> entry in Items(enumType, "entries"))
            {
                result.Entries.Add(new CppSchemaEnumEntry
                {
                    Name = (string)entry["name"]!,
                    Value = (long)entry["value"]!,
                });
            }
            module.Enums.Add(result);
        }
        return module;
    }

    private static IEnumerable<Dictionary<string, object?>> Items(Dictionary<string, object?> parent, string key)
    {
        foreach (object? item in (List<object?>)parent[key]!)
        {
            yield return (Dictionary<string, object?>)item!;
        }
    }
}

internal sealed class CppSchemaType
{
    public string Name = string.Empty;   // "zen::RigidBodyComponent"
    public string Kind = string.Empty;   // "class" / "struct"
    public string Base = string.Empty;
    public string Header = string.Empty; // Sources 相対パス
    public List<CppSchemaProperty> Properties = new();
}

internal sealed class CppSchemaProperty
{
    public string Name = string.Empty;
    public long? FieldId;
}

internal sealed class CppSchemaProduct
{
    public string Name = string.Empty;   // "zen::MaterialProduct"
    public string Header = string.Empty;
    public int Size;
    public int Align;
    public uint Version;                 // レイアウトハッシュ(C++ ProductTraits<T>::kVersion と同値)
    public uint TypeKey;                 // 型識別キー=完全修飾名の FNV-1a(kTypeKey と同値。IPC ルーティング用)
    public bool CsWriter;                // ZNSTRUCT(Product, CsWriter) — C# 生成 writer の対象(書き手が C#)
    public bool CsReader;                // ZNSTRUCT(Product, CsReader) — C# 生成 reader の対象(書き手が C++)
    public List<CppSchemaProductField> Fields = new();
}

internal sealed class CppSchemaProductField
{
    public string Name = string.Empty;
    public int FieldId;
    public string Type = string.Empty;   // "uint32_t" / "Guid" / "ProductStringRef" / "ProductSpan<T>"
    public int Offset;
    public int Size;
    public string? SpanElement;
}

internal sealed class CppSchemaEnum
{
    public string Name = string.Empty;
    public string Header = string.Empty;
    public List<CppSchemaEnumEntry> Entries = new();
}

internal sealed class CppSchemaEnumEntry
{
    public string Name = string.Empty;
    public long Value;
}
