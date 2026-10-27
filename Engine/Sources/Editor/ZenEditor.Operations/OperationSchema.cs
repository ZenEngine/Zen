using System;
using System.Text.Json;
using System.Text.Json.Nodes;
using System.Text.Json.Schema;
using System.Text.Json.Serialization;
using System.Text.Json.Serialization.Metadata;

namespace ZenEditor.Operations
{
    /// <summary>
    /// operation の JSON 表現の唯一の規約: プロパティ名は camelCase・enum は文字列・null は省略。辞書の鍵はデータ(項目名・パス)なので
    /// そのまま(`change.affected[].fields` の項目名を `assets.set` へ入れ直せる)。
    /// JSON-RPC の params/result、CLI の --json envelope、MCP の inputSchema/outputSchema がすべてこれを使う。
    /// Schema は自前生成せず標準の <see cref="JsonSchemaExporter"/> に任せる。
    /// </summary>
    public static class OperationSchema
    {
        public static readonly JsonSerializerOptions Json = new(JsonSerializerDefaults.Web)
        {
            PropertyNamingPolicy = JsonNamingPolicy.CamelCase,
            DefaultIgnoreCondition = JsonIgnoreCondition.WhenWritingNull,
            Converters = { new JsonStringEnumConverter(JsonNamingPolicy.CamelCase) },
            WriteIndented = false,
            // JsonSchemaExporter は resolver 明示が必須(既定の reflection resolver)。
            // IHasSummary.Summary は CLI の人間向け表示専用なので JSON(result / schema)には出さない。
            TypeInfoResolver = new DefaultJsonTypeInfoResolver { Modifiers = { HideSummary } },
        };

        private static void HideSummary(JsonTypeInfo info)
        {
            if (!typeof(IHasSummary).IsAssignableFrom(info.Type))
            {
                return;
            }
            for (int i = info.Properties.Count - 1; i >= 0; i--)
            {
                if (info.Properties[i].Name.Equals(nameof(IHasSummary.Summary), StringComparison.OrdinalIgnoreCase))
                {
                    info.Properties.RemoveAt(i);
                }
            }
        }

        public static readonly JsonSerializerOptions JsonIndented = new(Json) { WriteIndented = true };

        private static readonly JsonSchemaExporterOptions ExporterOptions = new()
        {
            TreatNullObliviousAsNonNullable = true,
        };

        public static JsonNode For(Type type) => Json.GetJsonSchemaAsNode(type, ExporterOptions);

        public static JsonNode InputSchema(OperationDescriptor descriptor) => For(descriptor.RequestType);

        public static JsonNode OutputSchema(OperationDescriptor descriptor) => For(descriptor.ResponseType);
    }
}
