using System;
using System.Collections.Generic;
using System.IO;
using System.Text;

namespace ZenEditor.Core.Serialization
{
    /// <summary>
    /// ZTBS(tagged binary)の**wire 単一真実源**: magic/version/Kind/名前テーブル/エンベロープ/
    /// フィールド枠/varint/zigzag。バイト規約は C++ の汎用リーダー <c>ParseTaggedBinary</c> と一致必須。
    ///
    /// この上に薄いアダプタが 2 つ乗る(入力モデルだけが違い、バイト出力は共有):
    ///  - <see cref="TaggedBinarySerializer"/> = C# POCO(reflection・CDO 差分)
    ///  - <see cref="StructValueTaggedCodec"/> = スキーマ駆動の ComponentInstance 値(名前=ランタイム reflection 契約)
    ///
    /// AssetSystemV2 の方針: **コンポーネント/スクリプト値は名前キー ZTBS のまま**(FieldId 化しない)。
    /// この core はその名前キー形式を 1 か所に集約したもの。
    /// </summary>
    internal static class TaggedBinaryFormat
    {
        public const uint Magic = 0x5342545Au; // 'ZTBS'
        public const ushort Version = 2;

        /// <summary>値種別(C++ <c>TaggedKind</c> と一致)。 </summary>
        public enum Kind : byte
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

        /// <summary>フィールド名の intern テーブル(初出順)。書きは 1 回、以降はインデックス参照。</summary>
        public sealed class NameTable
        {
            private readonly Dictionary<string, int> _index = new(StringComparer.Ordinal);
            private readonly List<string> _names = new();

            public int Intern(string name)
            {
                if (_index.TryGetValue(name, out int existing))
                {
                    return existing;
                }
                int id = _names.Count;
                _names.Add(name);
                _index[name] = id;
                return id;
            }

            public void Write(BinaryWriter writer)
            {
                writer.Write7BitEncodedInt(_names.Count);
                foreach (string name in _names)
                {
                    writer.Write(name);
                }
            }

            public static string[] Read(BinaryReader reader)
            {
                int count = reader.Read7BitEncodedInt();
                var names = new string[count];
                for (int i = 0; i < count; i++)
                {
                    names[i] = reader.ReadString();
                }
                return names;
            }
        }

        /// <summary>
        /// エンベロープ全体を組む: magic + version + 名前テーブル + 本体。**本体を先に書いて名前を採番**し、
        /// 名前テーブル→本体の順で出力する(両アダプタ共通の順序)。UTF-8 固定。
        /// </summary>
        public static byte[] WriteDocument(Action<BinaryWriter, NameTable> writeBody)
        {
            var names = new NameTable();
            using var body = new MemoryStream();
            using (var bodyWriter = new BinaryWriter(body, Encoding.UTF8, leaveOpen: true))
            {
                writeBody(bodyWriter, names);
            }

            using var stream = new MemoryStream();
            using var writer = new BinaryWriter(stream, Encoding.UTF8);
            writer.Write(Magic);
            writer.Write(Version);
            names.Write(writer);
            writer.Write(body.ToArray()); // 名前テーブルの直後に本体(残り全部)
            writer.Flush();
            return stream.ToArray();
        }

        /// <summary>magic/version を検証し名前テーブルを読む。reader は本体先頭に残す。UTF-8 前提。</summary>
        public static string[] ReadHeader(BinaryReader reader)
        {
            if (reader.ReadUInt32() != Magic)
            {
                throw new InvalidDataException("Invalid tagged binary stream.");
            }
            ushort version = reader.ReadUInt16();
            if (version != Version)
            {
                throw new NotSupportedException($"Unsupported tagged binary version: {version}");
            }
            return NameTable.Read(reader);
        }

        /// <summary>オブジェクトのフィールド枠を書く: [count]{ [nameIndex][length][valueBytes] }*。 </summary>
        public static void WriteFields(BinaryWriter writer, IReadOnlyList<(int NameIndex, byte[] Value)> fields)
        {
            writer.Write7BitEncodedInt(fields.Count);
            foreach ((int nameIndex, byte[] value) in fields)
            {
                writer.Write7BitEncodedInt(nameIndex);
                writer.Write7BitEncodedInt(value.Length); // 未知フィールドはこの長さで skip できる
                writer.Write(value);
            }
        }

        /// <summary>フィールド枠を読み、各フィールドの(nameIndex, valueBytes)をコールバックへ渡す。</summary>
        public static void ReadFields(BinaryReader reader, Action<int, byte[]> onField)
        {
            int count = reader.Read7BitEncodedInt();
            for (int i = 0; i < count; i++)
            {
                int nameIndex = reader.Read7BitEncodedInt();
                int length = reader.Read7BitEncodedInt();
                onField(nameIndex, reader.ReadBytes(length));
            }
        }

        // ===== varint / zigzag =====

        public static void WriteVarULong(BinaryWriter w, ulong v) => w.Write7BitEncodedInt64(unchecked((long)v));
        public static ulong ReadVarULong(BinaryReader r) => unchecked((ulong)r.Read7BitEncodedInt64());
        public static void WriteZigZag(BinaryWriter w, long v) => WriteVarULong(w, (ulong)((v << 1) ^ (v >> 63)));
        public static long ReadZigZag(BinaryReader r) { ulong u = ReadVarULong(r); return (long)(u >> 1) ^ -(long)(u & 1); }
    }
}
