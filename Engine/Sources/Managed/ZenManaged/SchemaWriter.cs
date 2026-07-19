using System.Text.Json;

namespace ZenManaged;

/// <summary>
/// スクリプト型 schema(JSON v1)のファイル出力。record の中身は <see cref="ScriptTypeDescriptor"/> が書く
/// (正=生成コード、フォールバック=reflection)ので、ここは並び(型名昇順)と参照型の重複排除だけを担う。
/// 出力形式は C++ SchemaDump と同一(エディタ ReflectionSchemaLoader がマージして読む)。
/// </summary>
internal static class SchemaWriter
{
    public static void Write(string outPath, List<ScriptTypeDescriptor> descriptors)
    {
        string? directory = Path.GetDirectoryName(outPath);
        if (!string.IsNullOrEmpty(directory))
        {
            Directory.CreateDirectory(directory);
        }

        descriptors.Sort((a, b) => string.CompareOrdinal(a.TypeName, b.TypeName)); // 決定論的出力

        // スクリプト型が参照する enum / ユーザー struct(スクリプト型の後に同時出力・完全名で重複排除)。
        var referenced = new SortedDictionary<string, Action<Utf8JsonWriter>>(StringComparer.Ordinal);
        foreach (ScriptTypeDescriptor descriptor in descriptors)
        {
            foreach ((string name, Action<Utf8JsonWriter> write) in descriptor.SchemaReferencedTypes)
            {
                referenced.TryAdd(name, write);
            }
        }

        using var stream = File.Create(outPath);
        using var writer = new Utf8JsonWriter(stream, new JsonWriterOptions { Indented = true });

        writer.WriteStartObject();
        writer.WriteNumber("schemaVersion", 1);
        writer.WriteString("generator", "ZenManaged ScriptSchema");
        writer.WriteStartArray("types");
        foreach (ScriptTypeDescriptor descriptor in descriptors)
        {
            descriptor.WriteSchemaRecord(writer);
        }
        foreach ((_, Action<Utf8JsonWriter> write) in referenced)
        {
            write(writer);
        }
        writer.WriteEndArray();
        writer.WriteEndObject();
    }
}
