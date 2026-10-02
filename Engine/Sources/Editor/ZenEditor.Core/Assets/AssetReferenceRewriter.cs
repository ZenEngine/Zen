using System;
using System.Buffers.Binary;
using System.Collections.Generic;
using System.IO;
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
            using var writer = new ZtfsWriter(payload.Length + 16);
            bool isDocument = TryRewriteDocument(payload, writer, map, ref replaced);
            return isDocument && replaced > 0 ? writer.ToArray() : null;
        }

        /// <summary>ZTFS document なら書き換えて writer へ書き true。非 ZTFS なら何も書かず false。</summary>
        private static bool TryRewriteDocument(
            ReadOnlySpan<byte> document, ZtfsWriter writer, IReadOnlyDictionary<AssetId, AssetId> map, ref int replaced)
        {
            var reader = new ZtfsReader(document);
            if (!ZtfsWireFormat.TryReadDocumentHeader(ref reader, out _))
            {
                return false; // 非 ZTFS(生バイナリ等)は不透明のまま
            }
            ZtfsWireFormat.WriteDocumentHeader(writer);
            RewriteRecord(ref reader, writer, map, ref replaced);
            return true;
        }

        private static void RewriteRecord(
            ref ZtfsReader reader, ZtfsWriter writer, IReadOnlyDictionary<AssetId, AssetId> map, ref int replaced)
        {
            while (!reader.End)
            {
                ReadOnlySpan<byte> valueBytes = ZtfsWireFormat.ReadField(ref reader, out string name, out Wire wire);
                ZtfsWireFormat.FieldScope field = ZtfsWireFormat.BeginField(writer, name);
                RewriteValue(wire, valueBytes, writer, map, ref replaced);
                ZtfsWireFormat.EndField(writer, field, wire);
            }
        }

        /// <summary>値 1 個を(参照なら差し替えて)writer へ直接書く。</summary>
        private static void RewriteValue(
            Wire wire, ReadOnlySpan<byte> valueBytes, ZtfsWriter writer,
            IReadOnlyDictionary<AssetId, AssetId> map, ref int replaced)
        {
            switch (wire)
            {
                case Wire.AssetRef:
                {
                    if (valueBytes.Length == 16)
                    {
                        var id = new AssetId(
                            BinaryPrimitives.ReadUInt64LittleEndian(valueBytes),
                            BinaryPrimitives.ReadUInt64LittleEndian(valueBytes[8..]));
                        if (id.IsValid && map.TryGetValue(id, out AssetId target))
                        {
                            replaced++;
                            writer.WriteUInt64(target.Low);
                            writer.WriteUInt64(target.High);
                            return;
                        }
                    }
                    writer.WriteBytes(valueBytes);
                    return;
                }
                case Wire.Bytes:
                {
                    // 入れ子 ZTFS ドキュメント(コンポーネント record 等)なら中も書き換える。それ以外は不透明。
                    // 差し替えが 1 件も無ければ元のバイト列のまま(再符号化しない)。
                    int before = replaced;
                    int start = writer.Length;
                    if (!TryRewriteDocument(valueBytes, writer, map, ref replaced) || replaced == before)
                    {
                        writer.Truncate(start);
                        writer.WriteBytes(valueBytes);
                    }
                    return;
                }
                case Wire.Struct:
                {
                    var reader = new ZtfsReader(valueBytes);
                    RewriteRecord(ref reader, writer, map, ref replaced);
                    return;
                }
                case Wire.Array:
                {
                    var reader = new ZtfsReader(valueBytes);
                    int count = ZtfsWireFormat.ReadArrayCount(ref reader);
                    ZtfsWireFormat.WriteArrayCount(writer, count);
                    for (int i = 0; i < count; i++)
                    {
                        ReadOnlySpan<byte> itemBytes = ZtfsWireFormat.ReadArrayItem(ref reader, out Wire itemWire);
                        ZtfsWireFormat.FieldScope item = ZtfsWireFormat.BeginArrayItem(writer);
                        RewriteValue(itemWire, itemBytes, writer, map, ref replaced);
                        ZtfsWireFormat.EndArrayItem(writer, item, itemWire);
                    }
                    return;
                }
                default:
                    writer.WriteBytes(valueBytes); // 終端値に参照は無い
                    return;
            }
        }
    }
}
