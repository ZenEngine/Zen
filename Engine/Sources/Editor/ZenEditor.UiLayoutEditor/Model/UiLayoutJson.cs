using System.Collections.Generic;
using System.Text.Json;
using System.Text.Json.Nodes;
using ZenEditor.Reflection;

namespace ZenEditor.UiLayoutEditor.Model
{
    /// <summary>
    /// マークアップ(オーサリング JSON)⇔ <see cref="UiWidgetNode"/> ツリー。
    /// 形は C++ <c>UiLayoutSerializer</c> と同一 —— <c>{ "type", "properties", "children" }</c>。
    /// 値の解釈は <see cref="PropertyValueJson"/>(既存のスキーマ駆動コーデック)へ丸ごと委譲するので、
    /// ここに型ごとの分岐は無い。欠落フィールドはスキーマ既定で埋める(C++ 側の疎な読み方と対)。
    /// </summary>
    public static class UiLayoutJson
    {
        public static UiWidgetNode? Parse(string markup, TypeRegistry registry, out string? error)
        {
            error = null;
            JsonNode? root;
            try
            {
                root = JsonNode.Parse(markup);
            }
            catch (JsonException ex)
            {
                error = $"JSON が壊れています: {ex.Message}";
                return null;
            }
            return ReadNode(root as JsonObject, registry, ref error);
        }

        public static string Write(UiWidgetNode root) =>
            WriteNode(root).ToJsonString(new JsonSerializerOptions { WriteIndented = true });

        private static UiWidgetNode? ReadNode(JsonObject? obj, TypeRegistry registry, ref string? error)
        {
            if (obj?["type"]?.GetValue<string>() is not { } typeName)
            {
                error ??= "ノードに type がありません。";
                return null;
            }
            if (registry.FindClass(typeName) is not { } cls)
            {
                error ??= $"未登録のウィジェット型です: {typeName}(reflection schema を再生成してください)";
                return null;
            }

            var properties = obj["properties"] as JsonObject;
            var values = new StructValue();
            foreach (Property field in registry.GetAllFields(cls))
            {
                JsonNode? value = properties?[field.Name];
                values.Fields[field.Name] = value == null
                    ? field.Default?.Clone() ?? DefaultValues.ForType(registry, field.Type)
                    : PropertyValueJson.Import(value.ToJsonString(), field.Type, registry)
                        ?? field.Default?.Clone() ?? DefaultValues.ForType(registry, field.Type);
            }

            var node = new UiWidgetNode(cls, values);
            if (obj["children"] is JsonArray children)
            {
                foreach (JsonNode? child in children)
                {
                    UiWidgetNode? parsed = ReadNode(child as JsonObject, registry, ref error);
                    if (parsed == null)
                    {
                        return null;
                    }
                    node.AddChild(parsed);
                }
            }
            return node;
        }

        private static JsonObject WriteNode(UiWidgetNode node)
        {
            var properties = new JsonObject();
            foreach (KeyValuePair<string, PropertyValue> field in node.Properties.Fields)
            {
                properties[field.Key] = JsonNode.Parse(PropertyValueJson.Export(field.Value));
            }

            var obj = new JsonObject
            {
                ["type"] = node.Type.Name,
                ["properties"] = properties,
            };
            if (node.Children.Count > 0)
            {
                var children = new JsonArray();
                foreach (UiWidgetNode child in node.Children)
                {
                    children.Add(WriteNode(child));
                }
                obj["children"] = children;
            }
            return obj;
        }
    }
}
