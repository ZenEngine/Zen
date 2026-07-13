using System.Text;

namespace ZenManaged;

/// <summary>
/// ZTBS(tagged binary)の読み取り側。エディタの StructValueTaggedCodec / TaggedBinarySerializer と
/// ビット規約完全一致(magic 'ZTBS'/v2/名前テーブル/7bit varint/zigzag。.NET BinaryWriter プリミティブ)。
/// スクリプトのプロパティ blob(SceneSync AttachComponent の fields)を name→値 の bag に読む。
/// 読めない値は無視(スキーマ進化に寛容=エディタ側と同じ方針)。
/// </summary>
internal static class TaggedBinary
{
    private const uint Magic = 0x5342545Au; // 'ZTBS'
    private const ushort Version = 2;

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
            int nameCount = reader.Read7BitEncodedInt();
            var names = new string[nameCount];
            for (int i = 0; i < nameCount; i++)
            {
                names[i] = reader.ReadString();
            }
            return ReadObject(reader, names);
        }
        catch
        {
            return null;
        }
    }

    private static Dictionary<string, object?> ReadObject(BinaryReader reader, string[] names)
    {
        var result = new Dictionary<string, object?>(StringComparer.Ordinal);
        int fieldCount = reader.Read7BitEncodedInt();
        for (int i = 0; i < fieldCount; i++)
        {
            int nameIndex = reader.Read7BitEncodedInt();
            int length = reader.Read7BitEncodedInt();
            byte[] bytes = reader.ReadBytes(length);
            if ((uint)nameIndex >= (uint)names.Length)
            {
                continue;
            }
            try
            {
                using var valueStream = new MemoryStream(bytes);
                using var valueReader = new BinaryReader(valueStream, Encoding.UTF8);
                result[names[nameIndex]] = ReadValue(valueReader, names);
            }
            catch
            {
                // 読めないフィールドは既定のまま。
            }
        }
        return result;
    }

    private static object? ReadValue(BinaryReader reader, string[] names)
    {
        var kind = (Kind)reader.ReadByte();
        switch (kind)
        {
            case Kind.Null: return null;
            case Kind.Bool: return reader.ReadBoolean();
            case Kind.Int:
            case Kind.Enum: return ReadZigZag(reader);
            case Kind.UInt: return unchecked((ulong)reader.Read7BitEncodedInt64());
            case Kind.Single: return reader.ReadSingle();
            case Kind.Double: return reader.ReadDouble();
            case Kind.String: return reader.ReadString();
            case Kind.Object: return ReadObject(reader, names);
            case Kind.Array:
            {
                int count = reader.Read7BitEncodedInt();
                var items = new List<object?>(count);
                for (int i = 0; i < count; i++)
                {
                    items.Add(ReadValue(reader, names));
                }
                return items;
            }
            default: return null;
        }
    }

    private static long ReadZigZag(BinaryReader reader)
    {
        ulong u = unchecked((ulong)reader.Read7BitEncodedInt64());
        return (long)(u >> 1) ^ -(long)(u & 1);
    }
}
