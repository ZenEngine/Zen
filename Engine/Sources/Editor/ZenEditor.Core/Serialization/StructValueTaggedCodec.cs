using System;
using System.Collections.Generic;
using System.IO;
using System.Text;
using ZenEditor.Core.Assets;
using ZenEditor.Reflection;

namespace ZenEditor.Core.Serialization
{
    /// <summary>
    /// スキーマ駆動の動的値(<see cref="StructValue"/>)⇄ ZTBS(tagged binary)の codec。
    /// <see cref="TaggedBinarySerializer"/> は C# POCO 専用(リフレクション)なので、ComponentInstance の
    /// StructValue(C++ reflection スキーマ由来の動的フィールド)はこちらで直列化する。**ビット規約は
    /// TaggedBinarySerializer と完全一致**(magic 'ZTBS'/v2/名前テーブル/7bit varint/zigzag)で、C++ 側は
    /// 同一の汎用リーダー `ParseTaggedBinary` + reflection(`ApplyTaggedFields`)で読む。
    ///
    /// 用途: ①SceneSync `AttachComponent` の fields payload(エディタ→ランタイム) ②Level 永続化の
    /// ComponentRecord.Fields(保存/読込)。**フィールド名がランタイム reflection との契約**。
    ///
    /// 対応 kind: Bool/Int/Float/Double/String/Enum/Struct(再帰)/Array(要素は同じ型記述で再帰)。
    /// ResourceRef(<see cref="ZnTypeRef.IsResourceRef"/>)は C++ に Guid 文字列 parse が無いため
    /// **Object{low: UInt, high: UInt}** で書く(単独フィールドの無効 guid はフィールド省略、
    /// 配列要素の無効 guid は **Null** = スロット位置を保つ)。値の書き分けは Property でなく
    /// <see cref="ZnTypeRef"/> を受けて再帰する(配列要素・struct 入れ子も同じ1関数)。
    /// </summary>
    public static class StructValueTaggedCodec
    {
        private const uint Magic = 0x5342545Au; // 'ZTBS'
        private const ushort Version = 2;

        // TaggedBinarySerializer.Kind と一致(C++ TaggedKind とも一致)。
        private enum Kind : byte
        {
            Null = 0,
            Bool = 1,
            Int = 2,
            UInt = 3,
            Single = 4,
            Double = 5,
            String = 6,
            Enum = 7,
            Object = 8,
            Array = 9,
        }

        /// <summary>コンポーネントの値バッグを ZTBS の完全な document(1 payload)へ直列化する。</summary>
        public static byte[] Encode(ZnClass type, StructValue values, TypeRegistry registry)
        {
            var names = new List<string>();
            var nameIndex = new Dictionary<string, int>(StringComparer.Ordinal);

            using var body = new MemoryStream();
            using (var bodyWriter = new BinaryWriter(body, Encoding.UTF8, leaveOpen: true))
            {
                WriteObject(bodyWriter, registry.GetAllFields(type), values, registry, names, nameIndex);
            }

            using var stream = new MemoryStream();
            using var writer = new BinaryWriter(stream, Encoding.UTF8);
            writer.Write(Magic);
            writer.Write(Version);
            writer.Write7BitEncodedInt(names.Count);
            foreach (string name in names)
            {
                writer.Write(name);
            }
            writer.Write(body.ToArray());
            writer.Flush();
            return stream.ToArray();
        }

        /// <summary>ZTBS document を読み、スキーマに従って target の値バッグへ上書きする(未知フィールドは skip)。</summary>
        public static void Decode(ReadOnlySpan<byte> data, ZnClass type, StructValue target, TypeRegistry registry)
        {
            using var stream = new MemoryStream(data.ToArray());
            using var reader = new BinaryReader(stream, Encoding.UTF8);
            if (reader.ReadUInt32() != Magic)
            {
                throw new InvalidDataException("Invalid tagged binary stream.");
            }
            if (reader.ReadUInt16() != Version)
            {
                throw new NotSupportedException("Unsupported tagged binary version.");
            }
            int nameCount = reader.Read7BitEncodedInt();
            var names = new string[nameCount];
            for (int i = 0; i < nameCount; i++)
            {
                names[i] = reader.ReadString();
            }
            ReadObject(reader, registry.GetAllFields(type), target, registry, names);
        }

        // ===== 書き込み =====

        private static void WriteObject(
            BinaryWriter writer, IReadOnlyList<Property> fields, StructValue values,
            TypeRegistry registry, List<string> names, Dictionary<string, int> nameIndex)
        {
            var written = new List<(int NameIndex, byte[] Value)>();
            foreach (Property field in fields)
            {
                if (values.Field(field.Name) is not { } value)
                {
                    continue;
                }
                byte[]? bytes = WriteValueToBytes(field, value, registry, names, nameIndex);
                if (bytes == null)
                {
                    continue; // 未対応 kind / 無効 guid はフィールドごと省略(欠落=既定のまま)
                }
                written.Add((Intern(field.Name, names, nameIndex), bytes));
            }

            writer.Write7BitEncodedInt(written.Count);
            foreach ((int index, byte[] value) in written)
            {
                writer.Write7BitEncodedInt(index);
                writer.Write7BitEncodedInt(value.Length); // 未知フィールドはこの長さで skip できる
                writer.Write(value);
            }
        }

        private static byte[]? WriteValueToBytes(
            Property field, PropertyValue value, TypeRegistry registry,
            List<string> names, Dictionary<string, int> nameIndex)
        {
            using var ms = new MemoryStream();
            using (var w = new BinaryWriter(ms, Encoding.UTF8, leaveOpen: true))
            {
                if (!WriteTypedValue(w, field.Type, value, registry, names, nameIndex))
                {
                    return null;
                }
            }
            return ms.ToArray();
        }

        /// <summary>型記述(ZnTypeRef)に従って値1個を書く。配列要素・struct 入れ子もこの1関数で再帰する。</summary>
        private static bool WriteTypedValue(
            BinaryWriter w, ZnTypeRef type, PropertyValue? value, TypeRegistry registry,
            List<string> names, Dictionary<string, int> nameIndex)
        {
            switch (type.Kind)
            {
                case TypeKind.Bool:
                    w.Write((byte)Kind.Bool);
                    w.Write((value as ScalarValue)?.AsBool() ?? false);
                    return true;
                case TypeKind.Int:
                    w.Write((byte)Kind.Int);
                    WriteZigZag(w, (value as ScalarValue)?.AsInt() ?? 0);
                    return true;
                case TypeKind.Float:
                    w.Write((byte)Kind.Single);
                    w.Write((float)((value as ScalarValue)?.AsDouble() ?? 0));
                    return true;
                case TypeKind.Double:
                    w.Write((byte)Kind.Double);
                    w.Write((value as ScalarValue)?.AsDouble() ?? 0);
                    return true;
                case TypeKind.String or TypeKind.Name:
                    // ResourceRef(アセット参照)は guid 文字列でなく {low,high} で書く(C++ が直接 Guid に読める)。
                    // 参照であることは型自身(ZnTypeRef.ResourceTypeId)が知っている=配列要素でも同じ分岐を通る。
                    if (type.IsResourceRef)
                    {
                        if (!AssetId.TryParse((value as ScalarValue)?.AsString(), out AssetId id) || !id.IsValid)
                        {
                            return false; // 参照なし。単独フィールドは省略、配列要素は Null(呼び出し側が書く)
                        }
                        w.Write((byte)Kind.Object);
                        w.Write7BitEncodedInt(2);
                        WriteField(w, Intern("low", names, nameIndex), inner =>
                        {
                            inner.Write((byte)Kind.UInt);
                            WriteVarULong(inner, id.Low);
                        });
                        WriteField(w, Intern("high", names, nameIndex), inner =>
                        {
                            inner.Write((byte)Kind.UInt);
                            WriteVarULong(inner, id.High);
                        });
                        return true;
                    }
                    w.Write((byte)Kind.String);
                    w.Write((value as ScalarValue)?.AsString() ?? string.Empty);
                    return true;
                case TypeKind.Enum:
                    w.Write((byte)Kind.Enum);
                    WriteZigZag(w, (value as EnumValue)?.Underlying ?? 0);
                    return true;
                case TypeKind.Struct:
                    if (value is not StructValue nested || type.StructId is not { } structId
                        || registry.FindStruct(structId) is not { } structType)
                    {
                        return false;
                    }
                    w.Write((byte)Kind.Object);
                    WriteObject(w, structType.Fields, nested, registry, names, nameIndex);
                    return true;
                case TypeKind.Array when type.Element is { } elementType:
                {
                    // Array = varint count + count×値(タグ付き)。要素が書けない場合(無効 guid 等)は Null を
                    // 書いて**スロット位置を保つ**(index=materialSlot のような位置意味論を壊さない)。
                    var array = value as ArrayValue;
                    int count = array?.Items.Count ?? 0;
                    w.Write((byte)Kind.Array);
                    w.Write7BitEncodedInt(count);
                    for (int i = 0; i < count; i++)
                    {
                        using var element = new MemoryStream();
                        using (var ew = new BinaryWriter(element, Encoding.UTF8, leaveOpen: true))
                        {
                            if (!WriteTypedValue(ew, elementType, array!.Items[i], registry, names, nameIndex))
                            {
                                element.SetLength(0);
                            }
                        }
                        if (element.Length > 0)
                        {
                            w.Write(element.ToArray());
                        }
                        else
                        {
                            w.Write((byte)Kind.Null);
                        }
                    }
                    return true;
                }
                default:
                    return false; // Object 参照等はコンポーネント未使用のため未対応
            }
        }

        private static void WriteField(BinaryWriter w, int nameIndex, Action<BinaryWriter> writeValue)
        {
            using var ms = new MemoryStream();
            using (var inner = new BinaryWriter(ms, Encoding.UTF8, leaveOpen: true))
            {
                writeValue(inner);
            }
            byte[] bytes = ms.ToArray();
            w.Write7BitEncodedInt(nameIndex);
            w.Write7BitEncodedInt(bytes.Length);
            w.Write(bytes);
        }

        // ===== 読み込み =====

        private static void ReadObject(
            BinaryReader reader, IReadOnlyList<Property> fields, StructValue target,
            TypeRegistry registry, string[] names)
        {
            int fieldCount = reader.Read7BitEncodedInt();
            for (int i = 0; i < fieldCount; i++)
            {
                int nameIndex = reader.Read7BitEncodedInt();
                int length = reader.Read7BitEncodedInt();
                byte[] valueBytes = reader.ReadBytes(length);

                string? name = (uint)nameIndex < (uint)names.Length ? names[nameIndex] : null;
                Property? field = null;
                if (name != null)
                {
                    foreach (Property candidate in fields)
                    {
                        if (candidate.Name == name)
                        {
                            field = candidate;
                            break;
                        }
                    }
                }
                if (field == null)
                {
                    continue; // 未知フィールドは skip
                }

                try
                {
                    using var vms = new MemoryStream(valueBytes);
                    using var vr = new BinaryReader(vms, Encoding.UTF8);
                    ReadValue(vr, field, target, registry, names);
                }
                catch
                {
                    // 型が変わった等で読めないフィールドは既定のまま(スキーマ進化に寛容)。
                }
            }
        }

        private static void ReadValue(
            BinaryReader r, Property field, StructValue target, TypeRegistry registry, string[] names)
        {
            PropertyValue? existing = target.Field(field.Name);
            if (ReadTypedValue(r, field.Type, existing, registry, names) is { } value)
            {
                target.Fields[field.Name] = value;
            }
        }

        /// <summary>
        /// 型記述(ZnTypeRef)に従って値1個を読む。配列要素・struct 入れ子もこの1関数で再帰する。
        /// kind 不一致/未対応は null(呼び出し側が既定のまま維持)。
        /// </summary>
        private static PropertyValue? ReadTypedValue(
            BinaryReader r, ZnTypeRef type, PropertyValue? existing, TypeRegistry registry, string[] names)
        {
            var kind = (Kind)r.ReadByte();
            switch (type.Kind)
            {
                case TypeKind.Bool when kind == Kind.Bool:
                    return new ScalarValue(r.ReadBoolean());
                case TypeKind.Int when kind is Kind.Int or Kind.Enum:
                    return new ScalarValue(ReadZigZag(r));
                case TypeKind.Float when kind == Kind.Single:
                    return new ScalarValue((double)r.ReadSingle());
                case TypeKind.Double when kind == Kind.Double:
                    return new ScalarValue(r.ReadDouble());
                case TypeKind.String or TypeKind.Name when kind == Kind.Object:
                    // ResourceRef の {low,high} → guid 文字列に戻す(エディタ内表現)。
                    return new ScalarValue(ReadResourceRef(r, names).ToString());
                case TypeKind.String or TypeKind.Name when kind == Kind.String:
                    return new ScalarValue(r.ReadString());
                case TypeKind.String or TypeKind.Name when kind == Kind.Null:
                    // 配列要素の「参照なし」スロット(書き込み側が Null で位置を保った)。
                    return new ScalarValue(string.Empty);
                case TypeKind.Enum when kind is Kind.Enum or Kind.Int:
                    return new EnumValue(ReadZigZag(r));
                case TypeKind.Struct when kind == Kind.Object:
                    if (type.StructId is { } structId && registry.FindStruct(structId) is { } structType)
                    {
                        var nested = existing as StructValue ?? new StructValue();
                        ReadObject(r, structType.Fields, nested, registry, names);
                        return nested;
                    }
                    return null;
                case TypeKind.Array when kind == Kind.Array && type.Element is { } elementType:
                {
                    int count = r.Read7BitEncodedInt();
                    var array = new ArrayValue();
                    for (int i = 0; i < count; i++)
                    {
                        // 要素は位置が意味を持つ(index=materialSlot 等)ので、読めない要素も既定値で場所を埋める。
                        array.Items.Add(ReadTypedValue(r, elementType, null, registry, names)
                            ?? new ScalarValue(string.Empty));
                    }
                    return array;
                }
                default:
                    return null; // kind 不一致は skip(既定のまま)
            }
        }

        private static AssetId ReadResourceRef(BinaryReader r, string[] names)
        {
            ulong low = 0;
            ulong high = 0;
            int fieldCount = r.Read7BitEncodedInt();
            for (int i = 0; i < fieldCount; i++)
            {
                int nameIndex = r.Read7BitEncodedInt();
                int length = r.Read7BitEncodedInt();
                byte[] bytes = r.ReadBytes(length);
                string? name = (uint)nameIndex < (uint)names.Length ? names[nameIndex] : null;
                if (name is not ("low" or "high") || bytes.Length == 0 || bytes[0] != (byte)Kind.UInt)
                {
                    continue;
                }
                using var ms = new MemoryStream(bytes, 1, bytes.Length - 1);
                using var vr = new BinaryReader(ms);
                ulong value = ReadVarULong(vr);
                if (name == "low") { low = value; } else { high = value; }
            }
            return new AssetId(low, high);
        }

        // ===== varint / zigzag(TaggedBinarySerializer と同一) =====

        private static int Intern(string name, List<string> names, Dictionary<string, int> index)
        {
            if (index.TryGetValue(name, out int existing))
            {
                return existing;
            }
            int id = names.Count;
            names.Add(name);
            index[name] = id;
            return id;
        }

        private static void WriteVarULong(BinaryWriter w, ulong v) => w.Write7BitEncodedInt64(unchecked((long)v));
        private static ulong ReadVarULong(BinaryReader r) => unchecked((ulong)r.Read7BitEncodedInt64());
        private static void WriteZigZag(BinaryWriter w, long v) => WriteVarULong(w, (ulong)((v << 1) ^ (v >> 63)));
        private static long ReadZigZag(BinaryReader r) { ulong u = ReadVarULong(r); return (long)(u >> 1) ^ -(long)(u & 1); }
    }
}
