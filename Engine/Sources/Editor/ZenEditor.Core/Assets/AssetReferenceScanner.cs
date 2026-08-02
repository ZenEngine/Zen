using System;
using System.Collections.Generic;
using System.IO;
using System.Text;
using ZenEditor.Core.Serialization;
using Wire = ZenEditor.Core.Serialization.ZtfsWire;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// .znasset のペイロード(ZTFS v2)から<b>アセット参照(AssetId)を抽出</b>する。
    /// v2 では参照は専用 wire 種別 <c>AssetRef</c> で型として区別されるため、ヒューリスティクスは一切ない
    /// (「16B Bytes = AssetId」「Guid 形式文字列」等の許容誤検出クラスは廃止)。
    /// Struct/Array は再帰し、Bytes が入れ子 ZTFS ドキュメントなら再帰スキャンする。
    /// デシリアライズ(型解決)を一切しないため速く、未知のアセット型でも動く。
    /// バイト列の形は <see cref="ZtfsWireFormat"/>(ビット契約の単一実装)に委譲する。
    /// </summary>
    public static class AssetReferenceScanner
    {
        /// <summary>payload を歩き、AssetRef の有効な AssetId を集める。壊れたデータは黙って打ち切る。</summary>
        public static HashSet<AssetId> ScanPayload(ReadOnlySpan<byte> payload)
        {
            var references = new HashSet<AssetId>();
            ScanDocumentInto(payload.ToArray(), references);
            return references;
        }

        private static void ScanDocumentInto(byte[] document, HashSet<AssetId> references)
        {
            try
            {
                using var stream = new MemoryStream(document);
                using var reader = new BinaryReader(stream, Encoding.UTF8);
                if (!ZtfsWireFormat.TryReadDocumentHeader(reader, out _))
                {
                    return; // 非 ZTFS v2(生バイナリ等)は参照なし扱い
                }
                WalkRecord(reader, stream.Length, references);
            }
            catch (Exception ex) when (ex is InvalidDataException or IOException or EndOfStreamException
                or FormatException or OutOfMemoryException)
            {
                // 壊れた/途中で切れたペイロードは「参照なし」として扱う(索引は次回 Refresh で再試行)。
                // InvalidDataException = ZtfsWireFormat の厳格読み(長さ不整合・不正 UTF-8 名)。
            }
        }

        private static void WalkRecord(BinaryReader reader, long endPosition, HashSet<AssetId> references)
        {
            while (reader.BaseStream.Position < endPosition)
            {
                (_, Wire wire, byte[] valueBytes) = ZtfsWireFormat.ReadFieldStrict(reader, endPosition);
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
                    int count = ZtfsWireFormat.ReadArrayCount(reader);
                    for (int i = 0; i < count; i++)
                    {
                        (Wire itemWire, byte[] itemBytes) = ZtfsWireFormat.ReadArrayItem(reader, valueBytes.Length);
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
