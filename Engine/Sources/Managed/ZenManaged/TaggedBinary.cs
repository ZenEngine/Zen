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

    private static long ReadZigZag(BinaryReader reader)
    {
        ulong u = unchecked((ulong)reader.Read7BitEncodedInt64());
        return (long)(u >> 1) ^ -(long)(u & 1);
    }
}
