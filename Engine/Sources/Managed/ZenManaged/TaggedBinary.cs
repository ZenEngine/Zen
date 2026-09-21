using System.Text;

namespace ZenManaged;

/// <summary>
/// ZTFS v2(名前キー・タグ付きバイナリ)の読み取り側。エディタの StructValueTaggedCodec /
/// FieldTaggedSerializer とビット規約完全一致(magic 'ZTFS'/v2/名前キー/長さ前置/7bit varint/zigzag)。
/// スクリプトのプロパティ blob(SceneSync AttachComponent の fields)を name→値 の bag に読む。
/// アセット参照は専用 wire 種別 ResourceRef(16B)で届き、<see cref="ResourceRef"/> として bag に載る。
/// 読めない値は無視(スキーマ進化に寛容=エディタ側と同じ方針)。
/// </summary>
internal static class TaggedBinary
{
    private const uint Magic = 0x5346545Au; // 'ZTFS'
    private const ushort Version = 2;

    private enum Wire : byte
    {
        Null = 0,
        Bool = 1,
        VarIntSigned = 2,
        VarIntUnsigned = 3,
        Fixed32 = 4,
        Fixed64 = 5,
        String = 6,
        Struct = 7,
        Array = 8,
        Bytes = 9,
        ResourceRef = 10,
        // 11..15 = 数学型 / Guid(スクリプトプロパティには現れない)
        ObjectRef = 16, // オブジェクト参照(16B = EntityHandle の raw + ComponentHandle の serial。C++ が id から変換済み)
    }

    /// <summary>document 全体を name→値 の bag に読む(壊れ/空は null)。</summary>
    public static Dictionary<string, object?>? Parse(ReadOnlySpan<byte> data)
    {
        if (data.Length < 6)
        {
            return null;
        }
        try
        {
            using var stream = new MemoryStream(data.ToArray());
            using var reader = new BinaryReader(stream, Encoding.UTF8);
            if (reader.ReadUInt32() != Magic || reader.ReadUInt16() != Version)
            {
                return null;
            }
            return ReadObject(reader, stream.Length);
        }
        catch
        {
            return null;
        }
    }

    private static Dictionary<string, object?> ReadObject(BinaryReader reader, long endPosition)
    {
        var result = new Dictionary<string, object?>(StringComparer.Ordinal);
        while (reader.BaseStream.Position < endPosition)
        {
            int nameLength = reader.Read7BitEncodedInt();
            byte[] nameBytes = reader.ReadBytes(nameLength);
            var wire = (Wire)reader.ReadByte();
            int length = reader.Read7BitEncodedInt();
            byte[] bytes = reader.ReadBytes(length);
            if (nameBytes.Length != nameLength || bytes.Length != length)
            {
                break; // 途中で切れたら以降は捨てる(bag は読めた分だけ)
            }
            try
            {
                result[Encoding.UTF8.GetString(nameBytes)] = ReadValue(wire, bytes);
            }
            catch
            {
                // 読めないフィールドは既定のまま。
            }
        }
        return result;
    }

    private static object? ReadValue(Wire wire, byte[] bytes)
    {
        using var stream = new MemoryStream(bytes);
        using var reader = new BinaryReader(stream, Encoding.UTF8);
        switch (wire)
        {
            case Wire.Null: return null;
            case Wire.Bool: return reader.ReadBoolean();
            case Wire.VarIntSigned: return ReadZigZag(reader);
            case Wire.VarIntUnsigned: return unchecked((ulong)reader.Read7BitEncodedInt64());
            case Wire.Fixed32: return reader.ReadSingle();
            case Wire.Fixed64: return reader.ReadDouble();
            case Wire.String: return Encoding.UTF8.GetString(bytes);
            case Wire.ResourceRef:
                return bytes.Length == 16
                    ? new ResourceRef { Low = reader.ReadUInt64(), High = reader.ReadUInt64() }
                    : null;
            case Wire.ObjectRef:
                return bytes.Length == 16
                    ? new TaggedObjectRef(reader.ReadUInt64(), reader.ReadUInt64())
                    : null;
            case Wire.Struct: return ReadObject(reader, bytes.Length);
            case Wire.Array:
            {
                int count = reader.Read7BitEncodedInt();
                var items = new List<object?>(count);
                for (int i = 0; i < count; i++)
                {
                    var itemWire = (Wire)reader.ReadByte();
                    int itemLength = reader.Read7BitEncodedInt();
                    byte[] itemBytes = reader.ReadBytes(itemLength);
                    if (itemBytes.Length != itemLength)
                    {
                        break;
                    }
                    items.Add(ReadValue(itemWire, itemBytes));
                }
                return items;
            }
            default: return null; // Bytes(不透明)等はスクリプトプロパティに現れない
        }
    }

    /// <summary>
    /// document の中のオブジェクト参照(wire ObjectRef)の Entity ハンドルを <paramref name="entityMap"/> で付け替えた**写し**を返す
    /// (長さは変わらない)。表に無いハンドルは 0(参照なし)。コンポーネントの serial は付け替え先が分からないので 0 にする
    /// (managed はコンポーネントを「Entity + 型」で引くので使わない)。壊れた document はそのまま返す。
    ///
    /// 用途: 二世界 PIE。editor world で取った blob の中のハンドルは editor world のもので、game world の複製では別の値になる。
    /// 値で読み替える(解釈時に表を引く)のではなく**バイト列を直す**のは、game world 由来の blob(実行時に spawn した Prefab 等)が
    /// 同じ raw 値を別の個体に使い得るため(二つの World は別々の slot_map)。直した blob を記録しておけばホットリロードでも正しい。
    /// </summary>
    public static byte[] RemapObjectRefs(byte[] data, IReadOnlyDictionary<ulong, ulong> entityMap, IReadOnlyDictionary<ulong, ulong>? componentMap = null)
    {
        if (data.Length < 6 || BitConverter.ToUInt32(data, 0) != Magic || BitConverter.ToUInt16(data, 4) != Version)
        {
            return data;
        }
        byte[] copy = (byte[])data.Clone();
        int position = 6;
        return RemapRecord(copy, ref position, copy.Length, entityMap, componentMap) ? copy : data;
    }

    private static bool RemapRecord(byte[] bytes, ref int position, int end, IReadOnlyDictionary<ulong, ulong> entityMap, IReadOnlyDictionary<ulong, ulong>? componentMap)
    {
        while (position < end)
        {
            if (!TryReadVarInt(bytes, ref position, end, out int nameLength) || position + nameLength > end)
            {
                return false;
            }
            position += nameLength;
            if (position >= end)
            {
                return false;
            }
            var wire = (Wire)bytes[position++];
            if (!TryReadVarInt(bytes, ref position, end, out int length) || position + length > end)
            {
                return false;
            }
            int valueEnd = position + length;
            if (!RemapValue(bytes, ref position, valueEnd, wire, entityMap, componentMap))
            {
                return false;
            }
            position = valueEnd;
        }
        return true;
    }

    private static bool RemapValue(byte[] bytes, ref int position, int end, Wire wire, IReadOnlyDictionary<ulong, ulong> entityMap, IReadOnlyDictionary<ulong, ulong>? componentMap)
    {
        switch (wire)
        {
            case Wire.ObjectRef:
            {
                if (end - position != 16)
                {
                    return false;
                }
                ulong entity = BitConverter.ToUInt64(bytes, position);
                ulong mapped = entity != 0 && entityMap.TryGetValue(entity, out ulong found) ? found : 0;
                BitConverter.TryWriteBytes(bytes.AsSpan(position, 8), mapped);
                // コンポーネント個体(serial)も複製先の個体へ写す。対応が無い(複製されなかった / 表が渡されていない)= 0 =
                // 個体を特定しない参照(受け手は Entity から型で引く)。
                ulong component = BitConverter.ToUInt64(bytes, position + 8);
                ulong mappedComponent = mapped != 0 && component != 0 && componentMap != null
                    && componentMap.TryGetValue(component, out ulong foundComponent) ? foundComponent : 0;
                BitConverter.TryWriteBytes(bytes.AsSpan(position + 8, 8), mappedComponent);
                return true;
            }
            case Wire.Struct:
                return RemapRecord(bytes, ref position, end, entityMap, componentMap);
            case Wire.Array:
            {
                if (!TryReadVarInt(bytes, ref position, end, out int count))
                {
                    return false;
                }
                for (int i = 0; i < count; i++)
                {
                    if (position >= end)
                    {
                        return false;
                    }
                    var itemWire = (Wire)bytes[position++];
                    if (!TryReadVarInt(bytes, ref position, end, out int itemLength) || position + itemLength > end)
                    {
                        return false;
                    }
                    int itemEnd = position + itemLength;
                    if (!RemapValue(bytes, ref position, itemEnd, itemWire, entityMap, componentMap))
                    {
                        return false;
                    }
                    position = itemEnd;
                }
                return true;
            }
            default:
                return true; // 参照を含まない(読み飛ばすだけ)
        }
    }

    private static bool TryReadVarInt(byte[] bytes, ref int position, int end, out int value)
    {
        value = 0;
        for (int shift = 0; shift < 35; shift += 7)
        {
            if (position >= end)
            {
                return false;
            }
            byte b = bytes[position++];
            value |= (b & 0x7F) << shift;
            if ((b & 0x80) == 0)
            {
                return value >= 0;
            }
        }
        return false;
    }

    private static long ReadZigZag(BinaryReader reader)
    {
        ulong u = unchecked((ulong)reader.Read7BitEncodedInt64());
        return (long)(u >> 1) ^ -(long)(u & 1);
    }
}

/// <summary>
/// ZTFS の wire ObjectRef(Entity / コンポーネントへの参照)。**届く値は実行時ハンドル** — エディタの id / cooked の id は、
/// ネイティブ側が managed へ渡す前に変換している(managed は id を見ない)。<see cref="Entity"/> = EntityHandle の raw
/// (0 = 参照なし / 相手が居ない)。<see cref="Component"/> = ComponentHandle の serial(managed はコンポーネントを
/// 「Entity + 型」で引くので使わない。診断用)。
/// </summary>
internal readonly record struct TaggedObjectRef(ulong Entity, ulong Component);
