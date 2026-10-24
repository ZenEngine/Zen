using System;
using System.Collections.Generic;
using System.Linq;
using System.Text.Json.Nodes;
using ZenEditor.Core.Assets;
using ZenEditor.Material.Model;
using ZenEditor.Material.Model.Nodes;

namespace ZenEditor.Material.Authoring
{
    /// <summary>
    /// JSON の宣言(ノード・結線・ピン既定値・出力設定)から <see cref="MaterialGraph"/> を組み立てる純関数。
    /// エディタのグラフ編集を経ずにマテリアルを作る入口(Operation <c>material.create</c>)が使う。
    ///
    /// <code>
    /// {
    ///   "output":   { "BlendMode": "Masked", "TwoSided": true },
    ///   "nodes":    { "albedo": { "type": "TextureSample", "ParameterName": "BaseColor", "SamplerKind": "Color" } },
    ///   "links":    { "Output.Base Color": "albedo.RGB" },
    ///   "defaults": { "Output.Roughness": 0.5 }
    /// }
    /// </code>
    /// <list type="bullet">
    /// <item><c>nodes</c>: id → { type, プロパティ… }。type はノードの CLR 名(末尾の "Node" は省略可・大小無視)。
    /// プロパティは詳細パネルに出る public 読み書きプロパティ(書き方は <see cref="JsonPropertyWriter"/>)。</item>
    /// <item><c>links</c>: 入力ピン "id.Pin" → 出力ピン "id.Pin"。出力ノードの id は "Output"。ピン名は表示名(空白込み)。</item>
    /// <item><c>defaults</c>: 未接続の入力ピンの既定値。</item>
    /// <item><c>output</c>: 出力ノードのプロパティ(BlendMode / ShadingModel / TwoSided / OpacityMaskClipValue)。</item>
    /// </list>
    /// 誤り(未知の型・ピン・プロパティ、型の合わない値)は全部集めて返し、1 つでもあればグラフを返さない。
    /// </summary>
    public static class MaterialGraphSpec
    {
        public const string OutputId = "Output";

        public static MaterialGraph? Build(JsonObject spec, JsonPropertyWriter.AssetResolver resolveAsset, out IReadOnlyList<string> errors)
        {
            var problems = new List<string>();
            var graph = new MaterialGraph();
            var nodes = new Dictionary<string, MaterialNode>(StringComparer.OrdinalIgnoreCase) { [OutputId] = graph.Output };

            foreach (KeyValuePair<string, JsonNode?> entry in spec)
            {
                if (entry.Key is not ("output" or "nodes" or "links" or "defaults"))
                {
                    problems.Add($"unknown top-level key '{entry.Key}' (expected output / nodes / links / defaults)");
                }
            }

            if (spec["output"] is JsonObject output)
            {
                JsonPropertyWriter.Apply(graph.Output, OutputId, output, resolveAsset, problems);
            }
            else if (spec["output"] != null)
            {
                problems.Add("'output' must be an object");
            }

            if (spec["nodes"] is JsonObject nodeSpecs)
            {
                int index = 0;
                foreach (KeyValuePair<string, JsonNode?> entry in nodeSpecs)
                {
                    if (nodes.ContainsKey(entry.Key))
                    {
                        problems.Add($"node id '{entry.Key}' is reserved or duplicated");
                        continue;
                    }
                    if (entry.Key.Contains('.'))
                    {
                        problems.Add($"node id '{entry.Key}' must not contain '.'");
                        continue;
                    }
                    if (entry.Value is not JsonObject nodeSpec || nodeSpec["type"] is not JsonValue typeValue
                        || !typeValue.TryGetValue(out string? typeName))
                    {
                        problems.Add($"node '{entry.Key}': expected an object with a string 'type'");
                        continue;
                    }
                    Type? nodeType = FindNodeType(typeName);
                    if (nodeType == null)
                    {
                        problems.Add($"node '{entry.Key}': unknown node type '{typeName}' (known: {string.Join(", ", NodeTypes.Keys.Order())})");
                        continue;
                    }
                    var node = (MaterialNode)Activator.CreateInstance(nodeType)!;
                    // 既定の配置: 出力ノードの左へ列状に並べる(EditorX/EditorY を指定すればそれが勝つ)。
                    node.EditorX = -40 - 280 * (index / 8);
                    node.EditorY = 40 + 160 * (index % 8);
                    index++;
                    var props = new JsonObject();
                    foreach (KeyValuePair<string, JsonNode?> prop in nodeSpec)
                    {
                        if (prop.Key != "type")
                        {
                            props[prop.Key] = prop.Value?.DeepClone();
                        }
                    }
                    JsonPropertyWriter.Apply(node, entry.Key, props, resolveAsset, problems);
                    graph.Add(node);
                    nodes[entry.Key] = node;
                }
            }
            else if (spec["nodes"] != null)
            {
                problems.Add("'nodes' must be an object (id -> node)");
            }

            if (spec["links"] is JsonObject links)
            {
                foreach (KeyValuePair<string, JsonNode?> link in links)
                {
                    NodePin? to = FindPin(nodes, link.Key, PinDirection.Input, problems);
                    string? fromText = link.Value is JsonValue v && v.TryGetValue(out string? s) ? s : null;
                    if (fromText == null)
                    {
                        problems.Add($"link '{link.Key}': value must be an output pin \"node.Pin\"");
                        continue;
                    }
                    NodePin? from = FindPin(nodes, fromText, PinDirection.Output, problems);
                    if (to != null && from != null)
                    {
                        if (ReferenceEquals(to.Owner, from.Owner))
                        {
                            problems.Add($"link '{link.Key}' <- '{fromText}': a node cannot feed itself");
                            continue;
                        }
                        graph.Connect(from, to);
                    }
                }
            }
            else if (spec["links"] != null)
            {
                problems.Add("'links' must be an object (\"node.InputPin\" -> \"node.OutputPin\")");
            }

            if (spec["defaults"] is JsonObject defaults)
            {
                foreach (KeyValuePair<string, JsonNode?> entry in defaults)
                {
                    NodePin? pin = FindPin(nodes, entry.Key, PinDirection.Input, problems);
                    if (pin == null)
                    {
                        continue;
                    }
                    if (!JsonPropertyWriter.TryGetFloat(entry.Value, out float value))
                    {
                        problems.Add($"default '{entry.Key}': expected a number");
                        continue;
                    }
                    pin.DefaultValue = value;
                }
            }
            else if (spec["defaults"] != null)
            {
                problems.Add("'defaults' must be an object (\"node.InputPin\" -> number)");
            }

            errors = problems;
            return problems.Count == 0 ? graph : null;
        }

        /// <summary>マテリアルノードの型表(CLR 名 → 型)。出力ノードは "Output" 予約なので含めない。</summary>
        public static IReadOnlyDictionary<string, Type> NodeTypes { get; } = typeof(MaterialNode).Assembly.GetTypes()
            .Where(t => t.IsSubclassOf(typeof(MaterialNode)) && !t.IsAbstract && t != typeof(MaterialOutputNode)
                && t.GetConstructor(Type.EmptyTypes) != null)
            .ToDictionary(t => t.Name, t => t, StringComparer.OrdinalIgnoreCase);

        private static Type? FindNodeType(string name)
        {
            if (NodeTypes.TryGetValue(name, out Type? type) || NodeTypes.TryGetValue(name + "Node", out type))
            {
                return type;
            }
            return null;
        }

        private static NodePin? FindPin(Dictionary<string, MaterialNode> nodes, string text, PinDirection direction, List<string> problems)
        {
            int dot = text.IndexOf('.');
            if (dot <= 0 || dot == text.Length - 1)
            {
                problems.Add($"'{text}': expected \"node.Pin\"");
                return null;
            }
            string nodeId = text[..dot];
            string pinName = text[(dot + 1)..];
            if (!nodes.TryGetValue(nodeId, out MaterialNode? node))
            {
                problems.Add($"'{text}': unknown node '{nodeId}'");
                return null;
            }
            IReadOnlyList<NodePin> pins = direction == PinDirection.Input ? node.Inputs : node.Outputs;
            NodePin? pin = pins.FirstOrDefault(p => string.Equals(p.Name, pinName, StringComparison.OrdinalIgnoreCase))
                ?? pins.FirstOrDefault(p => string.Equals(p.Name.Replace(" ", string.Empty), pinName.Replace(" ", string.Empty), StringComparison.OrdinalIgnoreCase));
            if (pin == null)
            {
                string kind = direction == PinDirection.Input ? "input" : "output";
                problems.Add($"'{text}': node '{nodeId}' has no {kind} pin '{pinName}' (pins: {string.Join(", ", pins.Select(p => p.Name))})");
            }
            return pin;
        }
    }
}
