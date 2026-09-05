using System;
using System.Collections.Generic;
using System.IO;
using System.Text;
using ZenEditor.Core.Serialization;
using Wire = ZenEditor.Core.Serialization.ZtfsWire;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// .znasset の payload(ZTFS v2)に含まれる<b>アセット参照(AssetRef)を別 id へ差し替える</b>。
    /// <see cref="AssetReferenceScanner"/> と同じ歩き方(Struct/Array 再帰・Bytes は入れ子 ZTFS なら再帰)で、
    /// 参照以外のバイト列は<b>そのまま再出力</b>する(デシリアライズ=型解決を一切しないので、未知の
    /// アセット型でも・C++ スキーマ駆動の StructValue 由来でも動く)。
    /// 用途: アセット削除時の「参照を置き換えて削除」。
    /// </summary>
    public static class AssetReferenceRewriter
    {
        /// <summary>
        /// payload 内の AssetRef を <paramref name="map"/>(旧 id → 新 id)で差し替えた新しい payload を返す。
        /// 1 件も一致しなければ null(呼び出し側は書き戻し不要)。非 ZTFS v2 payload も null。
        /// 壊れた payload は <see cref="InvalidDataException"/>(黙って壊したまま書き戻さない)。
        /// </summary>
        public static byte[]? Rewrite(ReadOnlySpan<byte> payload, IReadOnlyDictionary<AssetId, AssetId> map, out int replaced)
        {
            replaced = 0;
            if (map.Count == 0)
            {
                return null;
            }
            byte[] result = RewriteDocument(payload.ToArray(), map, ref replaced, out bool isDocument);
            return isDocument && replaced > 0 ? result : null;
        }

        private static byte[] RewriteDocument(
            byte[] document, IReadOnlyDictionary<AssetId, AssetId> map, ref int replaced, out bool isDocument)
        {
            using var input = new MemoryStream(document);
            using var reader = new BinaryReader(input, Encoding.UTF8);
            if (!ZtfsWireFormat.TryReadDocumentHeader(reader, out _))
            {
                isDocument = false;
                return document; // 非 ZTFS(生バイナリ等)は不透明のまま
            }
            isDocument = true;
            using var output = new MemoryStream(document.Length);
            using var writer = new BinaryWriter(output, Encoding.UTF8);
            ZtfsWireFormat.WriteDocumentHeader(writer);
            RewriteRecord(reader, input.Length, writer, map, ref replaced);
            return output.ToArray();
        }

        private static void RewriteRecord(
            BinaryReader reader, long endPosition, BinaryWriter writer,
            IReadOnlyDictionary<AssetId, AssetId> map, ref int replaced)
        {
            while (reader.BaseStream.Position < endPosition)
            {
                (string name, Wire wire, byte[] valueBytes) = ZtfsWireFormat.ReadFieldStrict(reader, endPosition);
                ZtfsWireFormat.WriteField(writer, name, wire, RewriteValue(wire, valueBytes, map, ref replaced));
            }
        }

        private static byte[] RewriteValue(
            Wire wire, byte[] valueBytes, IReadOnlyDictionary<AssetId, AssetId> map, ref int replaced)
        {
            switch (wire)
            {
                case Wire.AssetRef:
                {
                    if (valueBytes.Length != 16)
                    {
                        return valueBytes;
                    }
                    var id = new AssetId(BitConverter.ToUInt64(valueBytes, 0), BitConverter.ToUInt64(valueBytes, 8));
                    if (!id.IsValid || !map.TryGetValue(id, out AssetId target))
                    {
                        return valueBytes;
                    }
                    replaced++;
                    byte[] bytes = new byte[16];
                    BitConverter.TryWriteBytes(bytes.AsSpan(0, 8), target.Low);
                    BitConverter.TryWriteBytes(bytes.AsSpan(8, 8), target.High);
                    return bytes;
                }
                case Wire.Bytes:
                {
                    // 入れ子 ZTFS ドキュメント(コンポーネント record 等)なら中も書き換える。それ以外は不透明。
                    int before = replaced;
                    byte[] rewritten = RewriteDocument(valueBytes, map, ref replaced, out bool isDocument);
                    return isDocument && replaced > before ? rewritten : valueBytes;
                }
                case Wire.Struct:
                {
                    using var input = new MemoryStream(valueBytes);
                    using var reader = new BinaryReader(input, Encoding.UTF8);
                    using var output = new MemoryStream(valueBytes.Length);
                    using var writer = new BinaryWriter(output, Encoding.UTF8);
                    RewriteRecord(reader, valueBytes.Length, writer, map, ref replaced);
                    return output.ToArray();
                }
                case Wire.Array:
                {
                    using var input = new MemoryStream(valueBytes);
                    using var reader = new BinaryReader(input, Encoding.UTF8);
                    using var output = new MemoryStream(valueBytes.Length);
                    using var writer = new BinaryWriter(output, Encoding.UTF8);
                    int count = ZtfsWireFormat.ReadArrayCount(reader);
                    ZtfsWireFormat.WriteArrayCount(writer, count);
                    for (int i = 0; i < count; i++)
                    {
                        (Wire itemWire, byte[] itemBytes) = ZtfsWireFormat.ReadArrayItem(reader, valueBytes.Length);
                        ZtfsWireFormat.WriteArrayItem(writer, itemWire, RewriteValue(itemWire, itemBytes, map, ref replaced));
                    }
                    return output.ToArray();
                }
                default:
                    return valueBytes; // 終端値に参照は無い
            }
        }
    }
}
