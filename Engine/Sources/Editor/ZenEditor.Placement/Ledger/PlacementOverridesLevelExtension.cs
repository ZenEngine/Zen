using System;
using System.Collections.Generic;
using System.IO;
using System.Runtime.CompilerServices;
using System.Text.Json;
using System.Text.Json.Serialization;
using ZenEditor.Core.Assets;
using ZenEditor.Placement.Compile;

namespace ZenEditor.Placement.Ledger
{
    /// <summary>台帳の操作(native PlacementOverrideOp)。</summary>
    public enum PlacementOverrideOp : byte { Delete = 0, Move = 1, Pin = 2 }

    /// <summary>
    /// 台帳の 1 項目(§6.5)。Move/Pin は実体(レイヤー・種・TRS・seed)を丸ごと持つ = 元候補が消えても復元可。
    /// JSON では candidateId を 10 進文字列で運ぶ(u64 を JS 数値に落とさない)。位置は m(float)。
    /// </summary>
    public sealed class PlacementOverrideEntry
    {
        [JsonPropertyName("candidateId")] public string CandidateId { get; set; } = "0";
        [JsonPropertyName("op")] [JsonConverter(typeof(JsonStringEnumConverter<PlacementOverrideOp>))] public PlacementOverrideOp Op { get; set; }
        [JsonPropertyName("layerIndex")] public uint LayerIndex { get; set; }
        [JsonPropertyName("speciesIndex")] public uint SpeciesIndex { get; set; }
        [JsonPropertyName("sectorX")] public int SectorX { get; set; }
        [JsonPropertyName("sectorZ")] public int SectorZ { get; set; }
        [JsonPropertyName("x")] public float X { get; set; }
        [JsonPropertyName("y")] public float Y { get; set; }
        [JsonPropertyName("z")] public float Z { get; set; }
        [JsonPropertyName("scale")] public float Scale { get; set; } = 1.0f;
        [JsonPropertyName("rotation")] public uint Rotation { get; set; }
        [JsonPropertyName("seed")] public ushort Seed { get; set; }

        [JsonIgnore]
        public ulong CandidateIdValue
        {
            get => ulong.TryParse(CandidateId, out ulong v) ? v : 0;
            set => CandidateId = value.ToString();
        }
    }

    /// <summary>ドキュメント 1 つ分の台帳。</summary>
    public sealed class PlacementOverridesLedger
    {
        [JsonPropertyName("entries")] public List<PlacementOverrideEntry> Entries { get; set; } = new();
    }

    /// <summary>
    /// レベル(EntityAsset.Extensions)へ台帳を JSON ブロブ(Kind="placementoverrides")で往復させる。
    /// 焼きホストへ渡すときは <see cref="ToBinary"/> で 'PLOV' v1(native PlacementOverrides.h の 48 B レコード)に落とす。
    /// 変更は <see cref="Update"/> 経由(document を dirty にする。Undo には載せない)。
    /// </summary>
    public sealed class PlacementOverridesLevelExtension : IEntityDocumentExtension
    {
        public const string ExtensionKind = "placementoverrides";
        public const uint BinaryMagic = 0x564F4C50u; // 'PLOV'
        public const uint BinaryVersion = 1;
        public const int RecordSize = 48;

        private static readonly JsonSerializerOptions s_json = new() { WriteIndented = false };

        private readonly ConditionalWeakTable<EntityDocument, PlacementOverridesLedger> _ledgers = new();

        public string Kind => ExtensionKind;

        public event Action<EntityDocument>? Changed;

        public PlacementOverridesLedger Get(EntityDocument document) =>
            _ledgers.GetValue(document, _ => new PlacementOverridesLedger());

        /// <summary>項目を差し替えて保存対象にする。</summary>
        public void Update(EntityDocument document, IEnumerable<PlacementOverrideEntry> entries)
        {
            PlacementOverridesLedger ledger = Get(document);
            ledger.Entries = new List<PlacementOverrideEntry>(entries);
            document.MarkDirty();
            Changed?.Invoke(document);
        }

        public void Hydrate(EntityDocument document, byte[]? data)
        {
            _ledgers.AddOrUpdate(document, Decode(data) ?? new PlacementOverridesLedger());
        }

        public byte[]? Capture(EntityDocument document)
        {
            if (!_ledgers.TryGetValue(document, out PlacementOverridesLedger? ledger) || ledger.Entries.Count == 0)
            {
                return null; // 空の台帳は書かない(ブロブを持たないレベルと同じ形)
            }
            return Encode(ledger);
        }

        public static byte[] Encode(PlacementOverridesLedger ledger) => JsonSerializer.SerializeToUtf8Bytes(ledger, s_json);

        public static PlacementOverridesLedger? Decode(byte[]? data)
        {
            if (data is not { Length: > 0 })
            {
                return null;
            }
            try
            {
                return JsonSerializer.Deserialize<PlacementOverridesLedger>(data, s_json);
            }
            catch (JsonException)
            {
                return null; // 壊れたブロブは空で開く(レベル自体は開ける)
            }
        }

        /// <summary>
        /// 'PLOV' v1: magic u32, version u32, count u32, records × count。レコード(48 B、LE):
        /// candidateId u64 @0, op u8 @8, reserved u8 @9, seed u16 @10, layerIndex u32 @12, speciesIndex u32 @16,
        /// sectorX i32 @20, sectorZ i32 @24, x i32 @28, y i32 @32, z i32 @36(Q16.16), scale i32 @40(Q16.16), rotation u32 @44。
        /// </summary>
        public static byte[] ToBinary(IReadOnlyList<PlacementOverrideEntry> entries)
        {
            using var stream = new MemoryStream(12 + entries.Count * RecordSize);
            using var w = new BinaryWriter(stream);
            w.Write(BinaryMagic);
            w.Write(BinaryVersion);
            w.Write((uint)entries.Count);
            foreach (PlacementOverrideEntry e in entries)
            {
                w.Write(e.CandidateIdValue);
                w.Write((byte)e.Op);
                w.Write((byte)0);
                w.Write(e.Seed);
                w.Write(e.LayerIndex);
                w.Write(e.SpeciesIndex);
                w.Write(e.SectorX);
                w.Write(e.SectorZ);
                w.Write(PlacementQuantize.ToFixed(e.X));
                w.Write(PlacementQuantize.ToFixed(e.Y));
                w.Write(PlacementQuantize.ToFixed(e.Z));
                w.Write(PlacementQuantize.ToFixed(e.Scale));
                w.Write(e.Rotation);
            }
            w.Flush();
            return stream.ToArray();
        }

        /// <summary>'PLOV' v1 を読む。magic/version/長さ不整合は null。</summary>
        public static List<PlacementOverrideEntry>? FromBinary(ReadOnlySpan<byte> bytes)
        {
            if (bytes.Length < 12)
            {
                return null;
            }
            using var stream = new MemoryStream(bytes.ToArray());
            using var r = new BinaryReader(stream);
            uint magic = r.ReadUInt32(), version = r.ReadUInt32(), count = r.ReadUInt32();
            if (magic != BinaryMagic || version != BinaryVersion || bytes.Length < 12 + (long)count * RecordSize)
            {
                return null;
            }
            var list = new List<PlacementOverrideEntry>((int)count);
            for (uint i = 0; i < count; i++)
            {
                var e = new PlacementOverrideEntry { CandidateIdValue = r.ReadUInt64() };
                byte op = r.ReadByte();
                e.Op = op > 2 ? PlacementOverrideOp.Delete : (PlacementOverrideOp)op;
                r.ReadByte(); // reserved
                e.Seed = r.ReadUInt16();
                e.LayerIndex = r.ReadUInt32();
                e.SpeciesIndex = r.ReadUInt32();
                e.SectorX = r.ReadInt32();
                e.SectorZ = r.ReadInt32();
                e.X = PlacementQuantize.ToFloat(r.ReadInt32());
                e.Y = PlacementQuantize.ToFloat(r.ReadInt32());
                e.Z = PlacementQuantize.ToFloat(r.ReadInt32());
                e.Scale = PlacementQuantize.ToFloat(r.ReadInt32());
                e.Rotation = r.ReadUInt32();
                list.Add(e);
            }
            return list;
        }
    }
}
