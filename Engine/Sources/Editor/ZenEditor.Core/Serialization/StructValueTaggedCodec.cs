using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Text;
using ZenEditor.Core.Assets;
using ZenEditor.Reflection;
using Wire = ZenEditor.Core.Serialization.FieldTaggedSerializer.Wire;

namespace ZenEditor.Core.Serialization
{
    /// <summary>
    /// スキーマ駆動の動的値(<see cref="StructValue"/>)⇄ **ZTFS v2** の codec(ComponentInstance 用)。
    /// wire(magic 'ZTFS' v2・名前キー・長さ前置)は <see cref="FieldTaggedSerializer"/> と同一のビット契約で、
    /// 本クラスは「C++ reflection スキーマ由来の動的フィールドを歩く」入力モデルだけを担当する。
    /// C++ 側は同一の汎用リーダー <c>ParseFieldTagged</c> + reflection(<c>ApplyTaggedFields</c>)で読む。
    ///
    /// 用途: ①SceneSync <c>AttachComponent</c> の fields payload(エディタ→ランタイム) ②Level 永続化の
    /// ComponentRecord.Fields(保存/読込)。**フィールド名がランタイム reflection との契約**。
    ///
    /// 対応 kind: Bool/Int/Float/Double/String/Enum/Struct(再帰)/Array(要素は同じ型記述で再帰)。
    /// ResourceRef(<see cref="ZnTypeRef.IsResourceRef"/>)は **Wire.AssetRef(16B Low/High LE)** で書く
    /// (単独フィールドの無効 guid はフィールド省略、配列要素の無効 guid は **Null** = スロット位置を保つ)。
    /// </summary>
    public static class StructValueTaggedCodec
    {
        /// <summary>コンポーネントの値バッグを ZTFS v2 の完全な document(1 payload)へ直列化する。</summary>
        public static byte[] Encode(ZnClass type, StructValue values, TypeRegistry registry)
        {
            using var stream = new MemoryStream();
            using var writer = new BinaryWriter(stream, Encoding.UTF8);
            FieldTaggedSerializer.WriteDocumentHeader(writer);
            WriteObject(writer, registry.GetAllFields(type), values, registry);
            writer.Flush();
            return stream.ToArray();
        }

        /// <summary>ZTFS v2 document を読み、スキーマに従って target の値バッグへ上書きする(未知フィールドは skip)。</summary>
        public static void Decode(ReadOnlySpan<byte> data, ZnClass type, StructValue target, TypeRegistry registry)
        {
            using var stream = new MemoryStream(data.ToArray());
            using var reader = new BinaryReader(stream, Encoding.UTF8);
            FieldTaggedSerializer.ReadDocumentHeader(reader);
            ReadObject(reader, stream.Length, registry.GetAllFields(type), target, registry);
        }

        // ===== 書き込み =====

        private static void WriteObject(
            BinaryWriter writer, IReadOnlyList<Property> fields, StructValue values, TypeRegistry registry)
        {
            var written = new List<(string Name, Wire Wire, byte[] Bytes)>();
            foreach (Property field in fields)
            {
                if (values.Field(field.Name) is not { } value)
                {
                    continue;
                }
                if (EncodeTypedValue(field.Type, value, registry) is not { } encoded)
                {
                    continue; // 未対応 kind / 無効 guid はフィールドごと省略(欠落=既定のまま)
                }
                written.Add((field.Name, encoded.Wire, encoded.Bytes));
            }
            // 決定性: FieldTaggedSerializer と同じく名前 ordinal 昇順。
            foreach ((string name, Wire wire, byte[] bytes) in written.OrderBy(f => f.Name, StringComparer.Ordinal))
            {
                FieldTaggedSerializer.WriteField(writer, name, wire, bytes);
            }
        }

        /// <summary>型記述(ZnTypeRef)に従って値1個を符号化する。配列要素・struct 入れ子もこの1関数で再帰する。</summary>
        private static (Wire Wire, byte[] Bytes)? EncodeTypedValue(
            ZnTypeRef type, PropertyValue? value, TypeRegistry registry)
        {
            using var ms = new MemoryStream();
            using var w = new BinaryWriter(ms, Encoding.UTF8, leaveOpen: true);
            switch (type.Kind)
            {
                case TypeKind.Bool:
                    w.Write((value as ScalarValue)?.AsBool() ?? false);
                    return Finish(Wire.Bool);
                case TypeKind.Int:
                    FieldTaggedSerializer.WriteZigZag(w, (value as ScalarValue)?.AsInt() ?? 0);
                    return Finish(Wire.VarIntSigned);
                case TypeKind.Float:
                    w.Write((float)((value as ScalarValue)?.AsDouble() ?? 0));
                    return Finish(Wire.Fixed32);
                case TypeKind.Double:
                    w.Write((value as ScalarValue)?.AsDouble() ?? 0);
                    return Finish(Wire.Fixed64);
                case TypeKind.String or TypeKind.Name:
                    // ResourceRef(アセット参照)は AssetRef で書く(C++ が 16B を直接 Guid に読める)。
                    // 参照であることは型自身(ZnTypeRef.ResourceTypeId)が知っている=配列要素でも同じ分岐を通る。
                    if (type.IsResourceRef)
                    {
                        if (!AssetId.TryParse((value as ScalarValue)?.AsString(), out AssetId id) || !id.IsValid)
                        {
                            return null; // 参照なし。単独フィールドは省略、配列要素は Null(呼び出し側が書く)
                        }
                        w.Write(id.Low);
                        w.Write(id.High);
                        return Finish(Wire.AssetRef);
                    }
                    w.Write(Encoding.UTF8.GetBytes((value as ScalarValue)?.AsString() ?? string.Empty));
                    return Finish(Wire.String);
                case TypeKind.Enum:
                    FieldTaggedSerializer.WriteZigZag(w, (value as EnumValue)?.Underlying ?? 0);
                    return Finish(Wire.VarIntSigned);
                case TypeKind.Struct:
                    if (value is not StructValue nested || type.StructId is not { } structId
                        || registry.FindStruct(structId) is not { } structType)
                    {
                        return null;
                    }
                    WriteObject(w, structType.Fields, nested, registry);
                    return Finish(Wire.Struct);
                case TypeKind.Array when type.Element is { } elementType:
                {
                    // Array = varint count + count×[wireType u8][length varint][bytes]。要素が書けない場合
                    // (無効 guid 等)は Null を書いて**スロット位置を保つ**(index=materialSlot の位置意味論)。
                    var array = value as ArrayValue;
                    int count = array?.Items.Count ?? 0;
                    w.Write7BitEncodedInt(count);
                    for (int i = 0; i < count; i++)
                    {
                        if (EncodeTypedValue(elementType, array!.Items[i], registry) is { } element)
                        {
                            w.Write((byte)element.Wire);
                            w.Write7BitEncodedInt(element.Bytes.Length);
                            w.Write(element.Bytes);
                        }
                        else
                        {
                            w.Write((byte)Wire.Null);
                            w.Write7BitEncodedInt(0);
                        }
                    }
                    return Finish(Wire.Array);
                }
                default:
                    return null; // Object 参照等はコンポーネント未使用のため未対応
            }

            (Wire, byte[]) Finish(Wire wire)
            {
                w.Flush();
                return (wire, ms.ToArray());
            }
        }

        // ===== 読み込み =====

        private static void ReadObject(
            BinaryReader reader, long endPosition, IReadOnlyList<Property> fields, StructValue target,
            TypeRegistry registry)
        {
            while (reader.BaseStream.Position < endPosition)
            {
                (string name, Wire wire, byte[] valueBytes) = FieldTaggedSerializer.ReadFieldStrict(reader, endPosition);
                Property? field = fields.FirstOrDefault(candidate => candidate.Name == name);
                if (field == null)
                {
                    continue; // 未知フィールドは skip(スキーマの真実は C++ reflection 側)
                }
                if (ReadTypedValue(wire, valueBytes, field.Type, target.Field(field.Name), registry) is { } value)
                {
                    target.Fields[field.Name] = value;
                }
            }
        }

        /// <summary>
        /// 型記述(ZnTypeRef)に従って値1個を読む。配列要素・struct 入れ子もこの1関数で再帰する。
        /// kind 不一致/未対応は null(呼び出し側が既定のまま維持)。
        /// </summary>
        private static PropertyValue? ReadTypedValue(
            Wire wire, byte[] bytes, ZnTypeRef type, PropertyValue? existing, TypeRegistry registry)
        {
            using var ms = new MemoryStream(bytes);
            using var r = new BinaryReader(ms, Encoding.UTF8);
            switch (type.Kind)
            {
                case TypeKind.Bool when wire == Wire.Bool:
                    return new ScalarValue(r.ReadBoolean());
                case TypeKind.Int when wire == Wire.VarIntSigned:
                    return new ScalarValue(FieldTaggedSerializer.ReadZigZag(r));
                case TypeKind.Float when wire == Wire.Fixed32:
                    return new ScalarValue((double)r.ReadSingle());
                case TypeKind.Double when wire == Wire.Fixed64:
                    return new ScalarValue(r.ReadDouble());
                case TypeKind.String or TypeKind.Name when wire == Wire.AssetRef && bytes.Length == 16:
                    // ResourceRef の 16B → guid 文字列に戻す(エディタ内表現)。
                    return new ScalarValue(new AssetId(r.ReadUInt64(), r.ReadUInt64()).ToString());
                case TypeKind.String or TypeKind.Name when wire == Wire.String:
                    return new ScalarValue(Encoding.UTF8.GetString(bytes));
                case TypeKind.String or TypeKind.Name when wire == Wire.Null:
                    // 配列要素の「参照なし」スロット(書き込み側が Null で位置を保った)。
                    return new ScalarValue(string.Empty);
                case TypeKind.Enum when wire == Wire.VarIntSigned:
                    return new EnumValue(FieldTaggedSerializer.ReadZigZag(r));
                case TypeKind.Struct when wire == Wire.Struct:
                    if (type.StructId is { } structId && registry.FindStruct(structId) is { } structType)
                    {
                        var nested = existing as StructValue ?? new StructValue();
                        ReadObject(r, bytes.Length, structType.Fields, nested, registry);
                        return nested;
                    }
                    return null;
                case TypeKind.Array when wire == Wire.Array && type.Element is { } elementType:
                {
                    int count = r.Read7BitEncodedInt();
                    var array = new ArrayValue();
                    for (int i = 0; i < count; i++)
                    {
                        var itemWire = (Wire)r.ReadByte();
                        int itemLength = r.Read7BitEncodedInt();
                        byte[] itemBytes = r.ReadBytes(itemLength);
                        if (itemBytes.Length != itemLength)
                        {
                            throw new InvalidDataException("ストリームが途中で切れています(配列要素)。");
                        }
                        // 要素は位置が意味を持つ(index=materialSlot 等)ので、読めない要素も既定値で場所を埋める。
                        array.Items.Add(ReadTypedValue(itemWire, itemBytes, elementType, null, registry)
                            ?? new ScalarValue(string.Empty));
                    }
                    return array;
                }
                default:
                    return null; // kind 不一致は skip(既定のまま)
            }
        }
    }
}
