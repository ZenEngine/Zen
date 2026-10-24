using System.Text;
using System.Text.Json;

namespace Zen.Tools.ZenHeaderTool;

/// <summary>
/// モジュールの reflection 情報を <c>&lt;Module&gt;.schema.json</c> として出力する
/// (AssetSystemV2 §3「言語境界の交換契約」の単一真実源)。
///
/// C# 側(editor の source generator)がこれを消費して ProductWriter / enum ミラー等を生成する。
/// **決定的**であること: 型は完全名でソート、プロパティ/enum エントリは宣言順(意味を持つ順序)。
/// 出力はビルド成果物(コミットしない。ビルド順 Tools → Engine → Editor が前提)。
///
/// v1 の内容: 型(kind/base/properties[name, fieldId, attributes])+ enum(entries[name, value])。
/// product レイアウト(offset/align/FrozenPtr スロット)は N5 で拡張する。
/// </summary>
internal static class SchemaGenerator
{
    public const int SchemaFormatVersion = 1;

    public static string Generate(string moduleName, string sourcesRoot, List<ReflectedType> types,
        Dictionary<string, ProductTypeLayout>? productLayouts = null)
    {
        var options = new JsonWriterOptions { Indented = true };
        using var stream = new MemoryStream();
        using (var writer = new Utf8JsonWriter(stream, options))
        {
            writer.WriteStartObject();
            writer.WriteNumber("schemaFormatVersion", SchemaFormatVersion);
            writer.WriteString("module", moduleName);

            // 決定性: 完全名でソート(ファイル列挙順の OS 依存を持ち込まない)。
            var sorted = types
                .OrderBy(t => FullName(t), StringComparer.Ordinal)
                .ToList();

            writer.WriteStartArray("types");
            foreach (ReflectedType type in sorted.Where(t => t.Kind != ReflectedTypeKind.Enum && !t.IsProduct))
            {
                writer.WriteStartObject();
                writer.WriteString("name", FullName(type));
                writer.WriteString("kind", type.Kind == ReflectedTypeKind.Class ? "class" : "struct");
                if (type.BaseName.Length > 0)
                {
                    writer.WriteString("base", type.BaseName);
                }
                writer.WriteString("header", RelativeHeader(type, sourcesRoot));
                if (type.AddComponentMenu != null)
                {
                    writer.WriteString("addComponentMenu", type.AddComponentMenu);
                }
                writer.WriteStartArray("properties");
                foreach (ReflectedProperty property in type.Properties) // 宣言順(意味を持つ)
                {
                    writer.WriteStartObject();
                    writer.WriteString("name", property.Name);
                    if (property.FieldId is { } fieldId)
                    {
                        writer.WriteNumber("fieldId", fieldId);
                    }
                    if (property.Attributes.Count > 0)
                    {
                        writer.WriteStartArray("attributes");
                        foreach (string attribute in property.Attributes)
                        {
                            writer.WriteStringValue(attribute);
                        }
                        writer.WriteEndArray();
                    }
                    if (property.EditCondition != null)
                    {
                        writer.WriteString("editCondition", property.EditCondition);
                    }
                    if (property.Aliases.Count > 0)
                    {
                        writer.WriteStartArray("aliases");
                        foreach (string alias in property.Aliases)
                        {
                            writer.WriteStringValue(alias);
                        }
                        writer.WriteEndArray();
                    }
                    writer.WriteEndObject();
                }
                writer.WriteEndArray();
                writer.WriteEndObject();
            }
            writer.WriteEndArray();

            // product 型(ZNSTRUCT(Product))。offset/size/version は HeaderTool の計算値が単一真実
            // (C# ProductWriter はこの値を**そのまま**使う=両言語で layout を二重計算しない)。
            writer.WriteStartArray("products");
            foreach (ReflectedType type in sorted.Where(t => t.IsProduct))
            {
                ProductTypeLayout layout = productLayouts![type.Name];
                writer.WriteStartObject();
                writer.WriteString("name", FullName(type));
                writer.WriteString("header", RelativeHeader(type, sourcesRoot));
                writer.WriteNumber("size", layout.Size);
                writer.WriteNumber("align", layout.Align);
                writer.WriteNumber("version", layout.Version);
                writer.WriteNumber("typeKey", layout.TypeKey); // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
                if (type.HasCsWriter)
                {
                    // C# 生成 writer(<Module>.Products.g.cs)の対象(書き手が C# の product のみ)。
                    writer.WriteBoolean("csWriter", true);
                }
                if (type.HasCsReader)
                {
                    // C# 生成 reader の対象(書き手が C++・読み手が C# の blob。IPC のランタイム→エディタ便)。
                    writer.WriteBoolean("csReader", true);
                }
                writer.WriteStartArray("fields");
                foreach (ProductFieldLayout field in layout.Fields) // 宣言順
                {
                    writer.WriteStartObject();
                    writer.WriteString("name", field.Name);
                    writer.WriteNumber("fieldId", field.FieldId);
                    writer.WriteString("type", field.TypeText);
                    writer.WriteNumber("offset", field.Offset);
                    writer.WriteNumber("size", field.Size);
                    if (field.SpanElementType != null)
                    {
                        writer.WriteString("spanElement", field.SpanElementType);
                    }
                    writer.WriteEndObject();
                }
                writer.WriteEndArray();
                writer.WriteEndObject();
            }
            writer.WriteEndArray();

            writer.WriteStartArray("enums");
            foreach (ReflectedType type in sorted.Where(t => t.Kind == ReflectedTypeKind.Enum))
            {
                writer.WriteStartObject();
                writer.WriteString("name", FullName(type));
                writer.WriteString("header", RelativeHeader(type, sourcesRoot));
                writer.WriteStartArray("entries");
                foreach (ReflectedEnumEntry entry in type.EnumEntries) // 宣言順
                {
                    writer.WriteStartObject();
                    writer.WriteString("name", entry.Name);
                    writer.WriteNumber("value", entry.Value);
                    writer.WriteEndObject();
                }
                writer.WriteEndArray();
                writer.WriteEndObject();
            }
            writer.WriteEndArray();

            writer.WriteEndObject();
        }
        return Encoding.UTF8.GetString(stream.ToArray()) + Environment.NewLine;
    }

    private static string FullName(ReflectedType type) =>
        string.Join("::", type.NamespaceStack.Append(type.Name));

    private static string RelativeHeader(ReflectedType type, string sourcesRoot)
    {
        string relative = Path.GetRelativePath(sourcesRoot, type.HeaderPath);
        return relative.Replace('\\', '/'); // 決定性: パス区切りを正規化
    }
}
