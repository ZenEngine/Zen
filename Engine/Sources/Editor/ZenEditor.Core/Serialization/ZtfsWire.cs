using System.IO;
using System.Text;

namespace ZenEditor.Core.Serialization
{
    /// <summary>
    /// ZTFS v2 の wire 種別。C++ 側 <c>FieldTaggedReader.h</c> の <c>FieldWireType</c> と一致(ビット契約)。
    /// </summary>
    internal enum ZtfsWire : byte
    {
        Null = 0,
        Bool = 1,
        VarIntSigned = 2,   // zigzag(符号付き整数・enum)
        VarIntUnsigned = 3,
        Fixed32 = 4,        // float
        Fixed64 = 5,        // double
        String = 6,         // UTF-8(長さは field length が兼ねる)
        Struct = 7,         // ネスト record(多相なら先頭に "$type")
        Array = 8,          // [count: varint] { [wireType u8][length varint][bytes] }*
        Bytes = 9,          // 真に不透明なバイト列(byte[] / adapter 符号化の外部型)。参照はここに置かない
        AssetRef = 10,      // アセット参照(16B = Low u64 + High u64 LE)。AssetId / AssetId&lt;T&gt;

        // ===== first-class 数学型(v2 追加タグ。旧リーダーはフィールドレベルで length skip する)=====
        Float2 = 11,        // 8B  = f32 x, y(LE)。Vector2
        Float3 = 12,        // 12B = f32 x, y, z。Vector3
        Float4 = 13,        // 16B = f32 ×4。Vector4(x,y,z,w)/ Quaternion(x,y,z,w)/ LinearColor(r,g,b,a)
        Color32 = 14,       // 4B  = u8 r, g, b, a。Color(LDR)
        Guid = 15,          // 16B = RFC 4122(big-endian)。System.Guid の正準表現(旧: Wire.Bytes 特例)
        // オブジェクト参照(Entity / コンポーネント)。16B = entityId u64 + componentId u64。**ランタイムへ渡すとき専用**
        // (同期 / cook。保存形式では identity の文字列 = Wire.String)。受け側が id を実行時ハンドルへ変換する。
        ObjectRef = 16,
    }

    /// <summary>
    /// ZTFS v2 のビット契約(magic/version・フィールド/配列要素フレーミング・varint/zigzag)の**単一実装**。
    ///
    ///   stream := magic(u32 'ZTFS') version(u16 = 2) record
    ///   record := field*
    ///   field  := [nameLen: varint][name: UTF-8][wireType: u8][length: varint][value bytes]
    ///   array  := [count: varint] { [wireType: u8][length: varint][value bytes] }*
    ///
    /// 入力モデル([ZnProperty] reflection = <see cref="FieldTaggedSerializer"/> /
    /// C++ スキーマ駆動 StructValue = <see cref="StructValueTaggedCodec"/> /
    /// 参照スキャン = <c>AssetReferenceScanner</c>)はこの上に乗り、バイト列の形をここ以外で知らない。
    /// 読みは厳格・fail-loud(長さ不整合・不正 UTF-8 名は <see cref="InvalidDataException"/>)。
    /// </summary>
    internal static class ZtfsWireFormat
    {
        internal const uint Magic = 0x5346545Au; // 'ZTFS'
        internal const ushort Version = 2;

        // ===== document ヘッダ =====

        internal static void WriteDocumentHeader(BinaryWriter writer)
        {
            writer.Write(Magic);
            writer.Write(Version);
        }

        /// <summary>ヘッダを検証して読む(magic/version 不一致は InvalidDataException)。</summary>
        internal static void ReadDocumentHeader(BinaryReader reader)
        {
            if (reader.BaseStream.Length - reader.BaseStream.Position < 6 || reader.ReadUInt32() != Magic)
            {
                throw new InvalidDataException("Invalid field-tagged stream.");
            }
            ushort version = reader.ReadUInt16();
            if (version != Version)
            {
                throw new InvalidDataException($"Unsupported field-tagged version: {version}(v{Version} のみ)");
            }
        }

        /// <summary>ヘッダを投げずに判定して読む(スキャナ用)。非 ZTFS v2 は false。</summary>
        internal static bool TryReadDocumentHeader(BinaryReader reader, out ushort version)
        {
            version = 0;
            if (reader.BaseStream.Length - reader.BaseStream.Position < 6 || reader.ReadUInt32() != Magic)
            {
                return false;
            }
            version = reader.ReadUInt16();
            return version == Version;
        }

        // ===== フィールドフレーミング =====

        internal static void WriteField(BinaryWriter writer, string name, ZtfsWire wire, byte[] bytes)
        {
            byte[] nameBytes = Encoding.UTF8.GetBytes(name);
            writer.Write7BitEncodedInt(nameBytes.Length);
            writer.Write(nameBytes);
            writer.Write((byte)wire);
            writer.Write7BitEncodedInt(bytes.Length);
            writer.Write(bytes);
        }

        /// <summary>1 フィールドを厳格に読む(長さ検証・不正 UTF-8 名拒否)。</summary>
        internal static (string Name, ZtfsWire Wire, byte[] Bytes) ReadFieldStrict(BinaryReader reader, long endPosition)
        {
            int nameLength = reader.Read7BitEncodedInt();
            if (nameLength < 0 || nameLength > endPosition - reader.BaseStream.Position)
            {
                throw new InvalidDataException($"フィールド名長が不正です: {nameLength}");
            }
            byte[] nameBytes = reader.ReadBytes(nameLength);
            if (nameBytes.Length != nameLength)
            {
                throw new InvalidDataException("ストリームが途中で切れています(フィールド名)。");
            }
            string name;
            try
            {
                name = new UTF8Encoding(encoderShouldEmitUTF8Identifier: false, throwOnInvalidBytes: true)
                    .GetString(nameBytes);
            }
            catch (DecoderFallbackException e)
            {
                throw new InvalidDataException("フィールド名が不正な UTF-8 です。", e);
            }

            var wire = (ZtfsWire)reader.ReadByte();
            int length = reader.Read7BitEncodedInt();
            if (length < 0 || length > endPosition - reader.BaseStream.Position)
            {
                throw new InvalidDataException($"フィールド '{name}' の値長が不正です: {length}");
            }
            byte[] valueBytes = reader.ReadBytes(length);
            if (valueBytes.Length != length)
            {
                throw new InvalidDataException($"ストリームが途中で切れています(フィールド '{name}')。");
            }
            return (name, wire, valueBytes);
        }

        // ===== 配列要素フレーミング =====

        internal static void WriteArrayCount(BinaryWriter writer, int count) =>
            writer.Write7BitEncodedInt(count);

        internal static void WriteArrayItem(BinaryWriter writer, ZtfsWire wire, byte[] bytes)
        {
            writer.Write((byte)wire);
            writer.Write7BitEncodedInt(bytes.Length);
            writer.Write(bytes);
        }

        internal static int ReadArrayCount(BinaryReader reader)
        {
            int count = reader.Read7BitEncodedInt();
            if (count < 0)
            {
                throw new InvalidDataException($"配列長が不正です: {count}");
            }
            return count;
        }

        internal static (ZtfsWire Wire, byte[] Bytes) ReadArrayItem(BinaryReader reader, long endPosition)
        {
            var wire = (ZtfsWire)reader.ReadByte();
            int length = reader.Read7BitEncodedInt();
            if (length < 0 || length > endPosition - reader.BaseStream.Position)
            {
                throw new InvalidDataException($"配列要素の値長が不正です: {length}");
            }
            byte[] bytes = reader.ReadBytes(length);
            if (bytes.Length != length)
            {
                throw new InvalidDataException("ストリームが途中で切れています(配列要素)。");
            }
            return (wire, bytes);
        }

        // ===== varint / zigzag =====

        internal static void WriteVarULong(BinaryWriter w, ulong v) => w.Write7BitEncodedInt64(unchecked((long)v));
        internal static ulong ReadVarULong(BinaryReader r) => unchecked((ulong)r.Read7BitEncodedInt64());
        internal static void WriteZigZag(BinaryWriter w, long v) => WriteVarULong(w, (ulong)((v << 1) ^ (v >> 63)));
        internal static long ReadZigZag(BinaryReader r) { ulong u = ReadVarULong(r); return (long)(u >> 1) ^ -(long)(u & 1); }
    }
}
