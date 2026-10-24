using System.Globalization;
using System.Text.Json.Nodes;

namespace ZenEditor.Reflection
{
    /// <summary>
    /// PropertyValue ⇔ JSON 文字列(コピー&amp;ペースト等に使う)。
    /// 取り込み(<see cref="Import"/>)は対象の <see cref="ZnTypeRef"/> に従って解釈し、
    /// 不整合なフィールドは既定値で埋める(壊れた貼り付けでも落ちない)。
    /// </summary>
    public static class PropertyValueJson
    {
        public static string Export(PropertyValue value) =>
            (ToNode(value) ?? (JsonNode)JsonValue.Create(string.Empty)).ToJsonString();

        private static JsonNode? ToNode(PropertyValue value) => value switch
        {
            ScalarValue s => ScalarNode(s.Boxed),
            EnumValue e => JsonValue.Create(e.Underlying),
            StructValue st => StructNode(st),
            ArrayValue a => ArrayNode(a),
            ObjectRefValue o => new JsonObject { ["id"] = JsonValue.Create(o.Id), ["display"] = JsonValue.Create(o.Display) },
            _ => null,
        };

        private static JsonNode? ScalarNode(object? boxed) => boxed switch
        {
            bool b => JsonValue.Create(b),
            string s => JsonValue.Create(s),
            double d => JsonValue.Create(d),
            float f => JsonValue.Create((double)f),
            long l => JsonValue.Create(l),
            int i => JsonValue.Create((long)i),
            _ => boxed is null ? null : JsonValue.Create(boxed.ToString()),
        };

        private static JsonObject StructNode(StructValue st)
        {
            var obj = new JsonObject();
            foreach (System.Collections.Generic.KeyValuePair<string, PropertyValue> kv in st.Fields)
            {
                obj[kv.Key] = ToNode(kv.Value);
            }
            return obj;
        }

        private static JsonArray ArrayNode(ArrayValue a)
        {
            var arr = new JsonArray();
            foreach (PropertyValue item in a.Items)
            {
                arr.Add(ToNode(item));
            }
            return arr;
        }

        public static PropertyValue? Import(string text, ZnTypeRef type, TypeRegistry registry)
        {
            try
            {
                return FromNode(JsonNode.Parse(text), type, registry);
            }
            catch
            {
                return null;
            }
        }

        private static PropertyValue? FromNode(JsonNode? node, ZnTypeRef type, TypeRegistry registry)
        {
            switch (type.Kind)
            {
                case TypeKind.Bool: return new ScalarValue(GetBool(node));
                case TypeKind.Int: return new ScalarValue(GetInt64(node, type.IntegerType));
                case TypeKind.Float: return new ScalarValue((float)GetDouble(node));
                case TypeKind.Double: return new ScalarValue(GetDouble(node));
                case TypeKind.String:
                case TypeKind.Name: return new ScalarValue(GetString(node));
                case TypeKind.Enum: return new EnumValue(GetInt64(node, IntegerType.Int64));

                case TypeKind.Struct:
                    if (type.StructId is { } sid && registry.FindStruct(sid) is { } st)
                    {
                        var sv = new StructValue();
                        var obj = node as JsonObject;
                        foreach (Property f in st.Fields)
                        {
                            sv.Fields[f.Name] =
                                FromNode(obj?[f.Name], f.Type, registry) ?? DefaultValues.ForType(registry, f.Type);
                        }
                        return sv;
                    }
                    return null;

                case TypeKind.Array:
                case TypeKind.Set:
                    if (type.Element is { } elem && node is JsonArray ja)
                    {
                        var av = new ArrayValue();
                        foreach (JsonNode? item in ja)
                        {
                            PropertyValue? pv = FromNode(item, elem, registry);
                            if (pv != null)
                            {
                                av.Items.Add(pv);
                            }
                        }
                        return av;
                    }
                    return null;

                default: return null;
            }
        }

        private static double GetDouble(JsonNode? n)
        {
            if (n is null)
            {
                return 0;
            }
            try { return n.GetValue<double>(); }
            catch
            {
                return double.TryParse(n.ToString(), NumberStyles.Any, CultureInfo.InvariantCulture, out double d) ? d : 0;
            }
        }

        /// <summary>
        /// 整数は整数のまま読む(double を経由すると 2^53 を超える Int64 が丸まる。Prefab の上書きの保存・再適用で値が変わる)。
        /// UInt64 の上半分は Int64 の 2 の補数として持つ(書き出しの <c>long</c> と同じ表現)。文字列・小数点や指数の表記も
        /// 型に従って丸めずに読む(<see cref="IntegerText"/>)。読めない・型の範囲を超える入力は 0(壊れた貼り付けでも落ちない)。
        /// </summary>
        private static long GetInt64(JsonNode? n, IntegerType type)
        {
            if (n is not JsonValue value)
            {
                return 0;
            }
            if (value.TryGetValue(out long l)) // UInt64 の負の数 = 書き出し(Export)のビットパターン
            {
                return l;
            }
            if (value.TryGetValue(out ulong ul) && type == IntegerType.UInt64)
            {
                return unchecked((long)ul);
            }
            string text = value.TryGetValue(out string? s) ? s : value.ToJsonString();
            return IntegerText.TryParse(text, type, out long parsed) ? parsed : 0;
        }

        private static bool GetBool(JsonNode? n)
        {
            if (n is null)
            {
                return false;
            }
            try { return n.GetValue<bool>(); }
            catch { return bool.TryParse(n.ToString(), out bool b) && b; }
        }

        private static string GetString(JsonNode? n)
        {
            if (n is null)
            {
                return string.Empty;
            }
            try { return n.GetValue<string>(); }
            catch { return n.ToString(); }
        }
    }
}
