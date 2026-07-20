using System;
using System.Collections.Generic;
using System.IO;
using System.Text;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// .znasset のペイロード(ZTFS v2)から<b>アセット参照(AssetId)を抽出</b>する。
    /// v2 では参照は専用 wire 種別 <c>AssetRef</c> で型として区別されるため、ヒューリスティクスは一切ない
    /// (「16B Bytes = AssetId」「Guid 形式文字列」等の許容誤検出クラスは廃止)。
    /// Struct/Array は再帰し、Bytes が入れ子 ZTFS ドキュメントなら再帰スキャンする。
    /// デシリアライズ(型解決)を一切しないため速く、未知のアセット型でも動く。
    /// </summary>
    public static class AssetReferenceScanner
    {
        private const uint Magic = 0x5346545Au; // 'ZTFS'
        private const ushort Version = 2;

        // FieldTaggedSerializer.Wire と一致(ビット契約)。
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
            AssetRef = 10,
        }

        /// <summary>payload を歩き、AssetRef の有効な AssetId を集める。壊れたデータは黙って打ち切る。</summary>
        public static HashSet<AssetId> ScanPayload(ReadOnlySpan<byte> payload)
        {
            var references = new HashSet<AssetId>();
            ScanDocumentInto(payload.ToArray(), references);
            return references;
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
                    return; // 非 ZTFS v2(生バイナリ等)は参照なし扱い
                }
                WalkRecord(reader, stream.Length, references);
            }
            catch (Exception ex) when (ex is IOException or EndOfStreamException or FormatException or OutOfMemoryException)
            {
                // 壊れた/途中で切れたペイロードは「参照なし」として扱う(索引は次回 Refresh で再試行)。
            }
        }

        private static void WalkRecord(BinaryReader reader, long endPosition, HashSet<AssetId> references)
        {
            while (reader.BaseStream.Position < endPosition)
            {
                int nameLength = reader.Read7BitEncodedInt();
                if (nameLength < 0 || reader.ReadBytes(nameLength).Length != nameLength)
                {
                    throw new EndOfStreamException(); // 名前は参照抽出には不要(skip のみ)
                }
                var wire = (Wire)reader.ReadByte();
                int length = reader.Read7BitEncodedInt();
                byte[] valueBytes = reader.ReadBytes(length);
                if (valueBytes.Length != length)
                {
                    throw new EndOfStreamException();
                }
                WalkValue(wire, valueBytes, references);
            }
        }

        private static void WalkValue(Wire wire, byte[] valueBytes, HashSet<AssetId> references)
        {
            switch (wire)
            {
                case Wire.AssetRef:
                {
                    if (valueBytes.Length == 16)
                    {
                        var id = new AssetId(BitConverter.ToUInt64(valueBytes, 0), BitConverter.ToUInt64(valueBytes, 8));
                        if (id.IsValid)
                        {
                            references.Add(id);
                        }
                    }
                    return;
                }
                case Wire.Bytes:
                    // 入れ子 ZTFS ドキュメント(拡張データ等の不透明 blob)なら再帰スキャン。
                    ScanDocumentInto(valueBytes, references);
                    return;
                case Wire.Struct:
                {
                    using var stream = new MemoryStream(valueBytes);
                    using var reader = new BinaryReader(stream, Encoding.UTF8);
                    WalkRecord(reader, valueBytes.Length, references);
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
                        WalkValue(itemWire, itemBytes, references);
                    }
                    return;
                }
                default:
                    return; // 終端値(数値/bool/文字列/null)に参照は無い
            }
        }
    }
}
