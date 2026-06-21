using System.Collections.Generic;
using Google.Protobuf.Collections;
using ZenEditor.Reflection;
using Proto = ZenEditor.Ipc.Protocol;

namespace ZenEditor.Ipc
{
    /// <summary>
    /// <see cref="PropertyValue"/>(リフレクション値)⇔ gRPC の <see cref="Proto.PropertyValue"/> の変換。
    /// スカラ/enum は oneof で直接、struct/array は <see cref="PropertyValueJson"/> で json フィールドへ。
    /// </summary>
    public static class PropertyValueCodec
    {
        public static Proto.PropertyValue Encode(PropertyValue value) => value switch
        {
            ScalarValue s => EncodeScalar(s),
            EnumValue e => new Proto.PropertyValue { EnumValue = e.Underlying },
            _ => new Proto.PropertyValue { Json = PropertyValueJson.Export(value) }, // struct/array/objectref
        };

        private static Proto.PropertyValue EncodeScalar(ScalarValue s) => s.Boxed switch
        {
            bool b => new Proto.PropertyValue { BoolValue = b },
            string str => new Proto.PropertyValue { StringValue = str },
            double d => new Proto.PropertyValue { DoubleValue = d },
            float f => new Proto.PropertyValue { DoubleValue = f },
            long l => new Proto.PropertyValue { IntValue = l },
            int i => new Proto.PropertyValue { IntValue = i },
            _ => new Proto.PropertyValue { StringValue = s.AsString() },
        };

        /// <summary>
        /// proto → リフレクション値。スカラ/enum はスキーマ不要。json(struct/array)は <paramref name="type"/> +
        /// <paramref name="registry"/> が要る(無ければ null=スキップ)。
        /// </summary>
        public static PropertyValue? Decode(Proto.PropertyValue proto, ZnTypeRef? type = null, TypeRegistry? registry = null) =>
            proto.KindCase switch
            {
                Proto.PropertyValue.KindOneofCase.BoolValue => new ScalarValue(proto.BoolValue),
                Proto.PropertyValue.KindOneofCase.IntValue => new ScalarValue(proto.IntValue),
                Proto.PropertyValue.KindOneofCase.DoubleValue => new ScalarValue(proto.DoubleValue),
                Proto.PropertyValue.KindOneofCase.StringValue => new ScalarValue(proto.StringValue),
                Proto.PropertyValue.KindOneofCase.EnumValue => new EnumValue(proto.EnumValue),
                Proto.PropertyValue.KindOneofCase.Json =>
                    type is { } t && registry != null ? PropertyValueJson.Import(proto.Json, t, registry) : null,
                _ => null,
            };

        /// <summary>StructValue のフィールド群を proto の map へ(生成の初期値用)。</summary>
        public static void EncodeFields(StructValue values, MapField<string, Proto.PropertyValue> into)
        {
            foreach (KeyValuePair<string, PropertyValue> kv in values.Fields)
            {
                into[kv.Key] = Encode(kv.Value);
            }
        }

        /// <summary>
        /// proto の map を StructValue へ。型(<paramref name="cls"/>)+ registry があれば struct/array も
        /// フィールド型に従って復元する(無ければスカラ/enum のみ)。
        /// </summary>
        public static StructValue DecodeFields(MapField<string, Proto.PropertyValue> map, ZnClass? cls, TypeRegistry? registry)
        {
            var sv = new StructValue();
            foreach (KeyValuePair<string, Proto.PropertyValue> kv in map)
            {
                ZnTypeRef? fieldType = FieldType(cls, kv.Key, registry);
                if (Decode(kv.Value, fieldType, registry) is { } v)
                {
                    sv.Fields[kv.Key] = v;
                }
            }
            return sv;
        }

        private static ZnTypeRef? FieldType(ZnClass? cls, string name, TypeRegistry? registry)
        {
            if (cls == null || registry == null)
            {
                return null;
            }
            foreach (Property p in registry.GetAllFields(cls))
            {
                if (p.Name == name)
                {
                    return p.Type;
                }
            }
            return null;
        }
    }
}
