using System.Text.Json;

namespace ZenManaged;

/// <summary>
/// スクリプト型 schema(JSON v1)のファイル出力。record の中身は <see cref="ComponentDescriptor"/> が書く
/// (正=生成コード、フォールバック=reflection)ので、ここは並び(型名昇順)と参照型の重複排除だけを担う。
/// 出力形式は C++ SchemaDump と同一(エディタ ReflectionSchemaLoader がマージして読む)。
/// </summary>
internal static class SchemaWriter
{
    public static void Write(string outPath, List<ComponentDescriptor> descriptors, List<ScriptTypeEntry>? types = null)
    {
        types ??= new List<ScriptTypeEntry>();
        types.RemoveAll(static t => t.WriteSchemaRecord == null);
        types.Sort((a, b) => string.CompareOrdinal(a.TypeName, b.TypeName));
        string? directory = Path.GetDirectoryName(outPath);
        if (!string.IsNullOrEmpty(directory))
        {
            Directory.CreateDirectory(directory);
        }

        descriptors.Sort((a, b) => string.CompareOrdinal(a.TypeName, b.TypeName)); // 決定論的出力

        // スクリプト型が参照する enum / ユーザー struct / 中間の基底クラス(スクリプト型の後に同時出力・完全名で重複排除)。
        // 登録済みの型そのもの(別アセンブリの派生から基底として参照された登録型)は、登録側の record を正とする。
        var registered = new HashSet<string>(descriptors.Select(static d => d.TypeName), StringComparer.Ordinal);
        registered.UnionWith(types.Select(static t => t.TypeName));
        var referenced = new SortedDictionary<string, Action<Utf8JsonWriter>>(StringComparer.Ordinal);
        IEnumerable<KeyValuePair<string, Action<Utf8JsonWriter>>> allReferenced = descriptors
            .SelectMany(static d => d.SchemaReferencedTypes)
            .Concat(types.SelectMany(static t => t.SchemaReferencedTypes));
        foreach ((string name, Action<Utf8JsonWriter> write) in allReferenced)
        {
            if (!registered.Contains(name))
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
        foreach (ComponentDescriptor descriptor in descriptors)
        {
            descriptor.WriteSchemaRecord(writer);
        }
        foreach (ScriptTypeEntry type in types)
        {
            type.WriteSchemaRecord!(writer); // 型参照の候補階層([SubclassRoot] の根と派生)
        }
        foreach ((_, Action<Utf8JsonWriter> write) in referenced)
        {
            write(writer);
        }
        writer.WriteEndArray();
        writer.WriteEndObject();
    }
}
