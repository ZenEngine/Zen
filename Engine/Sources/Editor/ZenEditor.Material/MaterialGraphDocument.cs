using ZenEditor.Core.Serialization;
using System;
using System.Collections.Generic;
using System.ComponentModel;
using System.Globalization;
using System.Linq;
using System.Reflection;
using ZenEditor.Core.Assets;
using ZenEditor.Material.Model;
using ZenEditor.Material.Model.Nodes;
using ZenEditor.Mathematics;

namespace ZenEditor.Material
{
    public sealed class MaterialGraphDocument
    {
        [ZField(1)] public List<MaterialNodeRecord> Nodes { get; set; } = new();
        [ZField(2)] public List<MaterialConnectionRecord> Connections { get; set; } = new();

        public static MaterialGraphDocument FromGraph(MaterialGraph graph)
        {
            var document = new MaterialGraphDocument();
            var nodeToIndex = new Dictionary<MaterialNode, int>();

            foreach (MaterialNode node in graph.Nodes)
            {
                nodeToIndex[node] = document.Nodes.Count;
                document.Nodes.Add(MaterialNodeRecord.FromNode(node));
            }

            foreach (MaterialConnection connection in graph.Connections)
            {
                if (!nodeToIndex.TryGetValue(connection.From.Owner, out int fromNode)
                    || !nodeToIndex.TryGetValue(connection.To.Owner, out int toNode))
                {
                    continue;
                }

                document.Connections.Add(new MaterialConnectionRecord
                {
                    FromNode = fromNode,
                    FromPin = PinIndex(connection.From.Owner.Outputs, connection.From),
                    ToNode = toNode,
                    ToPin = PinIndex(connection.To.Owner.Inputs, connection.To),
                });
            }

            return document;
        }

        public MaterialGraph ToGraph()
        {
            var graph = new MaterialGraph();
            var indexToNode = new Dictionary<int, MaterialNode>();

            for (int i = 0; i < Nodes.Count; i++)
            {
                MaterialNodeRecord record = Nodes[i];
                MaterialNode? node = IsOutputNode(record.NodeType)
                    ? graph.Output
                    : record.CreateNode();
                if (node == null)
                {
                    continue;
                }

                record.ApplyTo(node);
                indexToNode[i] = node;
                if (node != graph.Output)
                {
                    graph.Add(node);
                }
            }

            foreach (MaterialConnectionRecord connection in Connections)
            {
                if (!indexToNode.TryGetValue(connection.FromNode, out MaterialNode? fromNode)
                    || !indexToNode.TryGetValue(connection.ToNode, out MaterialNode? toNode)
                    || connection.FromPin < 0
                    || connection.FromPin >= fromNode.Outputs.Count
                    || connection.ToPin < 0
                    || connection.ToPin >= toNode.Inputs.Count)
                {
                    continue;
                }

                graph.Connect(fromNode.Outputs[connection.FromPin], toNode.Inputs[connection.ToPin]);
            }

            return graph;
        }

        private static bool IsOutputNode(string nodeType) =>
            string.Equals(nodeType, typeof(MaterialOutputNode).FullName, StringComparison.Ordinal);

        private static int PinIndex(IReadOnlyList<NodePin> pins, NodePin pin)
        {
            for (int i = 0; i < pins.Count; i++)
            {
                if (ReferenceEquals(pins[i], pin))
                {
                    return i;
                }
            }

            return -1;
        }
    }

    public sealed class MaterialNodeRecord
    {
        [ZField(1)] public string NodeType { get; set; } = string.Empty;
        [ZField(2)] public double EditorX { get; set; }
        [ZField(3)] public double EditorY { get; set; }
        [ZField(4)] public List<float> InputDefaults { get; set; } = new();
        [ZField(5)] public List<MaterialNodePropertyRecord> Properties { get; set; } = new();

        public static MaterialNodeRecord FromNode(MaterialNode node)
        {
            var record = new MaterialNodeRecord
            {
                NodeType = node.GetType().FullName ?? node.GetType().Name,
                EditorX = node.EditorX,
                EditorY = node.EditorY,
                InputDefaults = node.Inputs.Select(p => p.DefaultValue).ToList(),
            };

            foreach (PropertyInfo property in SerializableProperties(node.GetType()))
            {
                if (MaterialNodePropertyRecord.TryCreate(property, node, out MaterialNodePropertyRecord? propertyRecord)
                    && propertyRecord != null)
                {
                    record.Properties.Add(propertyRecord);
                }
            }

            return record;
        }

        public MaterialNode? CreateNode()
        {
            Type? type = typeof(MaterialNode).Assembly.GetType(NodeType);
            if (type == null
                || type.IsAbstract
                || !typeof(MaterialNode).IsAssignableFrom(type)
                || type == typeof(MaterialOutputNode))
            {
                return null;
            }

            return Activator.CreateInstance(type) as MaterialNode;
        }

        public void ApplyTo(MaterialNode node)
        {
            node.EditorX = EditorX;
            node.EditorY = EditorY;

            for (int i = 0; i < InputDefaults.Count && i < node.Inputs.Count; i++)
            {
                node.Inputs[i].DefaultValue = InputDefaults[i];
            }

            Dictionary<string, MaterialNodePropertyRecord> propertyByName =
                Properties.ToDictionary(p => p.Name, StringComparer.Ordinal);
            foreach (PropertyInfo property in SerializableProperties(node.GetType()))
            {
                if (propertyByName.TryGetValue(property.Name, out MaterialNodePropertyRecord? saved))
                {
                    saved.ApplyTo(property, node);
                }
            }
        }

        private static IEnumerable<PropertyInfo> SerializableProperties(Type type) =>
            type.GetProperties(BindingFlags.Public | BindingFlags.Instance)
                .Where(p => p.CanRead
                    && p.CanWrite
                    && p.GetCustomAttribute<BrowsableAttribute>()?.Browsable != false
                    && MaterialNodePropertyRecord.Supports(p.PropertyType));
    }

    public sealed class MaterialNodePropertyRecord
    {
        [ZField(1)] public string Name { get; set; } = string.Empty;
        [ZField(2)] public string Value { get; set; } = string.Empty;

        public static bool Supports(Type type)
        {
            type = Nullable.GetUnderlyingType(type) ?? type;
            return type == typeof(string)
                || type == typeof(bool)
                || type == typeof(float)
                || type == typeof(double)
                || type == typeof(int)
                || type == typeof(uint)
                || type.IsEnum
                || type == typeof(LinearColor)
                || IsAssetId(type);
        }

        // AssetId(無印)/ AssetId&lt;T&gt;(型付き参照)。どちらも標準 Guid 文字列で保存する。
        private static bool IsAssetId(Type type) =>
            type == typeof(AssetId)
            || (type.IsGenericType && type.GetGenericTypeDefinition() == typeof(AssetId<>));

        public static bool TryCreate(PropertyInfo property, object owner, out MaterialNodePropertyRecord? record)
        {
            object? value = property.GetValue(owner);
            if (!TryFormat(value, property.PropertyType, out string? text))
            {
                record = null;
                return false;
            }

            record = new MaterialNodePropertyRecord { Name = property.Name, Value = text ?? string.Empty };
            return true;
        }

        public void ApplyTo(PropertyInfo property, object owner)
        {
            if (TryParse(Value, property.PropertyType, out object? parsed))
            {
                property.SetValue(owner, parsed);
            }
        }

        private static bool TryFormat(object? value, Type type, out string? text)
        {
            text = null;
            type = Nullable.GetUnderlyingType(type) ?? type;

            if (value == null)
            {
                text = string.Empty;
                return type == typeof(string);
            }
            if (type == typeof(string)) { text = (string)value; return true; }
            if (type == typeof(bool)) { text = ((bool)value) ? "true" : "false"; return true; }
            if (type == typeof(float)) { text = ((float)value).ToString("R", CultureInfo.InvariantCulture); return true; }
            if (type == typeof(double)) { text = ((double)value).ToString("R", CultureInfo.InvariantCulture); return true; }
            if (type == typeof(int)) { text = ((int)value).ToString(CultureInfo.InvariantCulture); return true; }
            if (type == typeof(uint)) { text = ((uint)value).ToString(CultureInfo.InvariantCulture); return true; }
            if (type.IsEnum) { text = value.ToString(); return true; }
            if (type == typeof(LinearColor))
            {
                var color = (LinearColor)value;
                text = string.Join(",",
                    color.R.ToString("R", CultureInfo.InvariantCulture),
                    color.G.ToString("R", CultureInfo.InvariantCulture),
                    color.B.ToString("R", CultureInfo.InvariantCulture),
                    color.A.ToString("R", CultureInfo.InvariantCulture));
                return true;
            }
            if (IsAssetId(type))
            {
                // AssetId / AssetId<T> ともに ToString() は標準 Guid 文字列(型付きは Value を委譲)。
                text = value.ToString() ?? string.Empty;
                return true;
            }

            return false;
        }

        private static bool TryParse(string text, Type type, out object? value)
        {
            value = null;
            type = Nullable.GetUnderlyingType(type) ?? type;

            if (type == typeof(string)) { value = text; return true; }
            if (type == typeof(bool) && bool.TryParse(text, out bool b)) { value = b; return true; }
            if (type == typeof(float) && float.TryParse(text, NumberStyles.Float, CultureInfo.InvariantCulture, out float f)) { value = f; return true; }
            if (type == typeof(double) && double.TryParse(text, NumberStyles.Float, CultureInfo.InvariantCulture, out double d)) { value = d; return true; }
            if (type == typeof(int) && int.TryParse(text, NumberStyles.Integer, CultureInfo.InvariantCulture, out int i)) { value = i; return true; }
            if (type == typeof(uint) && uint.TryParse(text, NumberStyles.Integer, CultureInfo.InvariantCulture, out uint u)) { value = u; return true; }
            if (type.IsEnum && Enum.TryParse(type, text, ignoreCase: false, out object? e)) { value = e; return true; }
            if (type == typeof(LinearColor))
            {
                string[] parts = text.Split(',');
                if (parts.Length == 4
                    && float.TryParse(parts[0], NumberStyles.Float, CultureInfo.InvariantCulture, out float r)
                    && float.TryParse(parts[1], NumberStyles.Float, CultureInfo.InvariantCulture, out float g)
                    && float.TryParse(parts[2], NumberStyles.Float, CultureInfo.InvariantCulture, out float b2)
                    && float.TryParse(parts[3], NumberStyles.Float, CultureInfo.InvariantCulture, out float a))
                {
                    value = new LinearColor(r, g, b2, a);
                    return true;
                }
            }
            if (IsAssetId(type) && AssetId.TryParse(text, out AssetId id))
            {
                // 無印はそのまま、型付き AssetId<T> は Value を渡す ctor で復元。
                value = type == typeof(AssetId) ? id : Activator.CreateInstance(type, id);
                return true;
            }

            return false;
        }
    }

    public sealed class MaterialConnectionRecord
    {
        [ZField(1)] public int FromNode { get; set; }
        [ZField(2)] public int FromPin { get; set; }
        [ZField(3)] public int ToNode { get; set; }
        [ZField(4)] public int ToPin { get; set; }
    }
}
