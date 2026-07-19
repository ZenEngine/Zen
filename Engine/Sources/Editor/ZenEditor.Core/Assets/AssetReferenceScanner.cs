using System;
using System.Collections.Generic;
using System.IO;
using System.Text;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// .znasset のペイロード(ZTBS tagged binary)から<b>アセット参照(AssetId)を抽出</b>する。
    /// ZTBS は全値が kind タグ付きなので、スキーマ(型)無しで構造を歩ける:
    ///  - <see cref="Serialization.TaggedBinarySerializer"/> は AssetId を Object{Low: UInt, High: UInt}、
    ///    AssetId&lt;T&gt; はそれを包む Object{Value: …} として書く。
    ///  - <see cref="Serialization.StructValueTaggedCodec"/>(コンポーネントの Fields)は ResourceRef を
    ///    Object{low: UInt, high: UInt} として書く(C++ 契約、小文字)。
    ///  - MaterialGraphDocument 等、プロパティバッグ経由の参照は<b>標準 Guid 文字列</b>で保存される。
    /// よって「フィールドが low/high(大小文字不問)の UInt だけで構成される Object」と
    /// 「Guid 形式の文字列(36 文字)」を参照として拾う。
    /// ComponentRecord.Fields のような入れ子 ZTBS ドキュメント(byte[] = UInt 配列として直列化される)は
    /// 先頭が ZTBS マジックなら再帰スキャンする。デシリアライズ(型解決)を一切しないため速く、
    /// 未知のアセット型/コンポーネント型でも動く。
    /// </summary>
    public static class AssetReferenceScanner
    {
        private const uint Magic = 0x5342545Au; // 'ZTBS'
        private const ushort Version = 2;

        // TaggedBinarySerializer.Kind / StructValueTaggedCodec.Kind と一致(ビット契約)。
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

        private const uint FieldTaggedMagic = 0x5346545Au; // 'ZTFS'(FieldTaggedSerializer。v2 source payload)

        /// <summary>
        /// payload を歩き、見つかった有効な AssetId を集める。magic で新旧を判別する
        /// ('ZTFS' = FieldTagged v2 / 'ZTBS' = 旧形式。旧 walker は入れ子ブロブ
        /// (ComponentRecord.Fields 等の ZTBS)用に v2 経路からも再帰で使う)。壊れたデータは黙って打ち切る。
        /// </summary>
        public static HashSet<AssetId> ScanPayload(ReadOnlySpan<byte> payload)
        {
            var references = new HashSet<AssetId>();
            byte[] bytes = payload.ToArray();
            if (bytes.Length >= 4 && BitConverter.ToUInt32(bytes, 0) == FieldTaggedMagic)
            {
                ScanFieldTaggedDocumentInto(bytes, references);
            }
            else
            {
                ScanDocumentInto(bytes, references);
            }
            return references;
        }

        // ===== FieldTagged('ZTFS')walker =====
        // FieldTaggedSerializer.Wire と一致(ビット契約)。全フィールドが長さ前置なのでスキーマ無しで歩ける。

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
        }

        private static void ScanFieldTaggedDocumentInto(byte[] document, HashSet<AssetId> references)
        {
            if (document.Length < 6)
            {
                return;
            }
            try
            {
                using var stream = new MemoryStream(document);
                using var reader = new BinaryReader(stream, Encoding.UTF8);
                if (reader.ReadUInt32() != FieldTaggedMagic)
                {
                    return;
                }
                reader.ReadUInt16(); // version(前方互換: wire 形式が変わったら version++ と同時にここも更新)
                WalkFieldTaggedRecord(reader, stream.Length, references);
            }
            catch (Exception ex) when (ex is IOException or EndOfStreamException or FormatException or OutOfMemoryException)
            {
                // 壊れた/途中で切れたペイロードは「参照なし」として扱う。
            }
        }

        private static void WalkFieldTaggedRecord(BinaryReader reader, long endPosition, HashSet<AssetId> references)
        {
            while (reader.BaseStream.Position < endPosition)
            {
                reader.Read7BitEncodedInt(); // fieldId(参照抽出には不要)
                var wire = (Wire)reader.ReadByte();
                int length = reader.Read7BitEncodedInt();
                byte[] valueBytes = reader.ReadBytes(length);
                if (valueBytes.Length != length)
                {
                    throw new EndOfStreamException();
                }
                WalkFieldTaggedValue(wire, valueBytes, references);
            }
        }

        private static void WalkFieldTaggedValue(Wire wire, byte[] valueBytes, HashSet<AssetId> references)
        {
            switch (wire)
            {
                case Wire.Bytes:
                    // AssetId は adapter 経由の 16B 固定(Low, High LE)。それ以外の Bytes は
                    // 入れ子ドキュメント(ZTBS/ZTFS ブロブ)なら再帰スキャン。
                    if (valueBytes.Length == 16)
                    {
                        var id = new AssetId(BitConverter.ToUInt64(valueBytes, 0), BitConverter.ToUInt64(valueBytes, 8));
                        if (id.IsValid)
                        {
                            references.Add(id);
                        }
                    }
                    else if (valueBytes.Length >= 6)
                    {
                        uint magic = BitConverter.ToUInt32(valueBytes, 0);
                        if (magic == Magic)
                        {
                            ScanDocumentInto(valueBytes, references); // ZTBS ブロブ(ComponentRecord.Fields 等)
                        }
                        else if (magic == FieldTaggedMagic)
                        {
                            ScanFieldTaggedDocumentInto(valueBytes, references);
                        }
                    }
                    return;
                case Wire.String:
                {
                    // Guid 形式の文字列は参照として扱う(Material ノードプロパティ等。旧 walker と同じ許容誤検出)。
                    string text = Encoding.UTF8.GetString(valueBytes);
                    if (text.Length == 36 && AssetId.TryParse(text, out AssetId parsed) && parsed.IsValid)
                    {
                        references.Add(parsed);
                    }
                    return;
                }
                case Wire.Struct:
                {
                    using var stream = new MemoryStream(valueBytes);
                    using var reader = new BinaryReader(stream, Encoding.UTF8);
                    WalkFieldTaggedRecord(reader, valueBytes.Length, references);
                    return;
                }
                case Wire.Array:
                {
                    using var stream = new MemoryStream(valueBytes);
                    using var reader = new BinaryReader(stream, Encoding.UTF8);
                    int count = reader.Read7BitEncodedInt();
                    for (int i = 0; i < count; i++)
                    {
                        var itemWire = (Wire)reader.ReadByte();
                        int itemLength = reader.Read7BitEncodedInt();
                        byte[] itemBytes = reader.ReadBytes(itemLength);
                        if (itemBytes.Length != itemLength)
                        {
                            throw new EndOfStreamException();
                        }
                        WalkFieldTaggedValue(itemWire, itemBytes, references);
                    }
                    return;
                }
                default:
                    return; // 終端値(数値/bool/null)に参照は無い
            }
        }

        private static void ScanDocumentInto(byte[] document, HashSet<AssetId> references)
        {
            if (document.Length < 6)
            {
                return;
            }
            try
            {
                using var stream = new MemoryStream(document);
                using var reader = new BinaryReader(stream, Encoding.UTF8);
                if (reader.ReadUInt32() != Magic || reader.ReadUInt16() != Version)
                {
                    return;
                }
                int nameCount = reader.Read7BitEncodedInt();
                var names = new string[nameCount];
                for (int i = 0; i < nameCount; i++)
                {
                    names[i] = reader.ReadString();
                }
                WalkObjectBody(reader, names, references);
            }
            catch (Exception ex) when (ex is IOException or EndOfStreamException or FormatException or OutOfMemoryException)
            {
                // 壊れた/途中で切れたペイロードは「参照なし」として扱う(ビューアは他アセットの走査を続ける)。
            }
        }

        // Object 本体(fieldCount + [nameIdx, len, value]×N)。ルートも入れ子もこの形。
        private static void WalkObjectBody(BinaryReader reader, string[] names, HashSet<AssetId> references)
        {
            int fieldCount = reader.Read7BitEncodedInt();

            // AssetId 判定: 全フィールドが low/high(大小文字不問)の UInt だけで構成される Object。
            // (OmitDefaultValues により片方だけ書かれることもあるので 1..2 フィールドを許容。)
            bool onlyIdParts = fieldCount is 1 or 2;
            ulong low = 0;
            ulong high = 0;
            var nested = new List<byte[]>(fieldCount);

            for (int i = 0; i < fieldCount; i++)
            {
                int nameIndex = reader.Read7BitEncodedInt();
                int length = reader.Read7BitEncodedInt();
                byte[] valueBytes = reader.ReadBytes(length);
                if (valueBytes.Length != length)
                {
                    throw new EndOfStreamException();
                }

                string? name = (uint)nameIndex < (uint)names.Length ? names[nameIndex] : null;
                bool isLow = string.Equals(name, "low", StringComparison.OrdinalIgnoreCase);
                bool isHigh = string.Equals(name, "high", StringComparison.OrdinalIgnoreCase);
                if ((isLow || isHigh) && valueBytes.Length > 1 && valueBytes[0] == (byte)Kind.UInt)
                {
                    ulong value = ReadVarULong(valueBytes.AsSpan(1));
                    if (isLow) { low = value; } else { high = value; }
                    continue; // UInt 終端なので中に参照は無い(再帰不要)
                }

                onlyIdParts = false;
                nested.Add(valueBytes);
            }

            if (onlyIdParts)
            {
                var id = new AssetId(low, high);
                if (id.IsValid)
                {
                    references.Add(id);
                }
                return;
            }
            foreach (byte[] valueBytes in nested)
            {
                using var stream = new MemoryStream(valueBytes);
                using var valueReader = new BinaryReader(stream, Encoding.UTF8);
                WalkValue(valueReader, names, references);
            }
        }

        // kind タグ付きの値1個を消費する(参照を収集しつつストリームを正しく進める)。
        // 戻り値は Array の byte[] 復元用(UInt 終端値)。
        private static (Kind Kind, ulong UInt) WalkValue(BinaryReader reader, string[] names, HashSet<AssetId> references)
        {
            var kind = (Kind)reader.ReadByte();
            switch (kind)
            {
                case Kind.Null:
                    return (kind, 0);
                case Kind.Bool:
                    reader.ReadBoolean();
                    return (kind, 0);
                case Kind.Int:
                case Kind.Enum:
                    reader.Read7BitEncodedInt64();
                    return (kind, 0);
                case Kind.UInt:
                    return (kind, unchecked((ulong)reader.Read7BitEncodedInt64()));
                case Kind.Single:
                    reader.ReadSingle();
                    return (kind, 0);
                case Kind.Double:
                    reader.ReadDouble();
                    return (kind, 0);
                case Kind.String:
                {
                    // Guid 形式の文字列はアセット参照として扱う(MaterialGraphDocument のノードプロパティ等)。
                    // ペイロード中に「たまたま Guid 形式」の非参照文字列が入る余地はほぼ無い(誤検出は許容)。
                    string text = reader.ReadString();
                    if (text.Length == 36 && AssetId.TryParse(text, out AssetId parsed) && parsed.IsValid)
                    {
                        references.Add(parsed);
                    }
                    return (kind, 0);
                }
                case Kind.Object:
                    WalkObjectBody(reader, names, references);
                    return (kind, 0);
                case Kind.Array:
                {
                    int count = reader.Read7BitEncodedInt();
                    // byte[](ComponentRecord.Fields 等)は UInt 要素の Array として直列化される。
                    // 全要素が 0..255 の UInt ならバイト列を復元し、ZTBS マジックで始まれば
                    // 入れ子ドキュメントとして再帰スキャンする(コンポーネント内の ResourceRef を拾う経路)。
                    List<byte>? bytes = count >= 8 ? new List<byte>(count) : null;
                    for (int i = 0; i < count; i++)
                    {
                        (Kind elementKind, ulong value) = WalkValue(reader, names, references);
                        if (bytes != null && elementKind == Kind.UInt && value <= byte.MaxValue)
                        {
                            bytes.Add((byte)value);
                        }
                        else
                        {
                            bytes = null;
                        }
                    }
                    if (bytes is { Count: >= 8 }
                        && bytes[0] == 0x5A && bytes[1] == 0x54 && bytes[2] == 0x42 && bytes[3] == 0x53) // 'ZTBS' LE
                    {
                        ScanDocumentInto(bytes.ToArray(), references);
                    }
                    return (kind, 0);
                }
                default:
                    throw new FormatException($"Unknown tagged value kind: {kind}");
            }
        }

        private static ulong ReadVarULong(ReadOnlySpan<byte> bytes)
        {
            using var stream = new MemoryStream(bytes.ToArray());
            using var reader = new BinaryReader(stream);
            return unchecked((ulong)reader.Read7BitEncodedInt64());
        }
    }
}
