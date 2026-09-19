using System;
using System.Buffers.Binary;
using System.Collections.Generic;
using System.IO;
using ZenEditor.Core;
using ZenEditor.Placement.Model;
using ZenEditor.Placement.Recipe;
using ZenEditor.Primitives;

namespace ZenEditor.Placement.Heatmap
{
    /// <summary>焼き product の型テーブル 1 行(メッシュ・元のレイヤー/種・フラグ)。</summary>
    public readonly record struct PlacementStatsType(AssetId MeshId, int LayerIndex, int SpeciesIndex, uint Flags);

    /// <summary>
    /// 焼き product('PLCD')のセクタ統計(ProceduralLandscape.md §8「バジェット」)。native <c>ZenWritePlacementSectorStats</c> の raw
    /// (u32 'PLST', u32 version, u32 sectorsX, u32 sectorsZ, u32 typeCount, f32 originX, f32 originZ, f32 sectorSize,
    /// 型 × typeCount {guid16, u32 layer, u32 species, u32 flags}, セクタ × n {u32 count, u32 pinned, u32 essential, u32 perType[typeCount]})を読む。
    /// </summary>
    public sealed class PlacementSectorStats
    {
        public const uint Magic = 0x54534C50; // 'PLST'

        public int SectorsX { get; private init; }
        public int SectorsZ { get; private init; }
        public float OriginX { get; private init; }
        public float OriginZ { get; private init; }
        public float SectorMeters { get; private init; } = 128.0f;
        public IReadOnlyList<PlacementStatsType> Types { get; private init; } = Array.Empty<PlacementStatsType>();
        /// <summary>index = sz × sectorsX + sx。</summary>
        public uint[] Counts { get; private init; } = Array.Empty<uint>();
        public uint[] Pinned { get; private init; } = Array.Empty<uint>();
        public uint[] Essential { get; private init; } = Array.Empty<uint>();
        /// <summary>[sector × typeCount + type]。</summary>
        public uint[] PerType { get; private init; } = Array.Empty<uint>();

        public int SectorIndex(int sx, int sz) => sz * SectorsX + sx;

        /// <summary>セクタに現れる型の数(個体 1 以上)。</summary>
        public int TypeCount(int sector)
        {
            int n = 0;
            for (int t = 0; t < Types.Count; t++)
            {
                if (PerType[sector * Types.Count + t] > 0) n++;
            }
            return n;
        }

        /// <summary>セクタのレイヤー別個体数(型テーブルのレイヤー index で合算)。</summary>
        public uint LayerCount(int sector, int layerIndex)
        {
            uint n = 0;
            for (int t = 0; t < Types.Count; t++)
            {
                if (Types[t].LayerIndex == layerIndex) n += PerType[sector * Types.Count + t];
            }
            return n;
        }

        /// <summary>
        /// 予算超過のセクタ(レイヤーの <see cref="PlacementBudgetDefinition.MaxPerSector"/> を超えた個体数)。焼きは予算で根個体を落とすので、
        /// 超過は台帳の固定個体(Move/Pin)や essential が予算を上回った時にだけ起きる。layers = 焼いたレイヤー列(レシピと同じ順)。
        /// 戻り値 = (sx, sz, layerIndex, count, max)。
        /// </summary>
        public List<(int Sx, int Sz, int Layer, uint Count, int Max)> OverBudget(IReadOnlyList<PlacementLayerDefinition> layers)
        {
            var over = new List<(int, int, int, uint, int)>();
            for (int sz = 0; sz < SectorsZ; sz++)
            {
                for (int sx = 0; sx < SectorsX; sx++)
                {
                    int s = SectorIndex(sx, sz);
                    for (int l = 0; l < layers.Count; l++)
                    {
                        int max = layers[l].Budget.MaxPerSector;
                        if (max <= 0) continue;
                        uint count = LayerCount(s, l);
                        if (count > (uint)max) over.Add((sx, sz, l, count, max));
                    }
                }
            }
            return over;
        }

        public static bool TryParse(ReadOnlySpan<byte> raw, out PlacementSectorStats stats)
        {
            stats = new PlacementSectorStats();
            if (raw.Length < 32 || BinaryPrimitives.ReadUInt32LittleEndian(raw) != Magic || BinaryPrimitives.ReadUInt32LittleEndian(raw[4..]) != 1)
            {
                return false;
            }
            uint sx = BinaryPrimitives.ReadUInt32LittleEndian(raw[8..]);
            uint sz = BinaryPrimitives.ReadUInt32LittleEndian(raw[12..]);
            uint typeCount = BinaryPrimitives.ReadUInt32LittleEndian(raw[16..]);
            if (sx == 0 || sz == 0 || sx > 4096 || sz > 4096 || typeCount > 65536)
            {
                return false;
            }
            float originX = BinaryPrimitives.ReadSingleLittleEndian(raw[20..]);
            float originZ = BinaryPrimitives.ReadSingleLittleEndian(raw[24..]);
            float sectorMeters = BinaryPrimitives.ReadSingleLittleEndian(raw[28..]);
            long sectors = (long)sx * sz;
            long need = 32 + typeCount * 28L + sectors * (3 + typeCount) * 4L;
            if (raw.Length < need)
            {
                return false;
            }
            int o = 32;
            var types = new PlacementStatsType[typeCount];
            for (int t = 0; t < typeCount; t++)
            {
                ulong low = BinaryPrimitives.ReadUInt64LittleEndian(raw[o..]);
                ulong high = BinaryPrimitives.ReadUInt64LittleEndian(raw[(o + 8)..]);
                types[t] = new PlacementStatsType(new AssetId(low, high),
                    (int)BinaryPrimitives.ReadUInt32LittleEndian(raw[(o + 16)..]),
                    (int)BinaryPrimitives.ReadUInt32LittleEndian(raw[(o + 20)..]),
                    BinaryPrimitives.ReadUInt32LittleEndian(raw[(o + 24)..]));
                o += 28;
            }
            var counts = new uint[sectors];
            var pinned = new uint[sectors];
            var essential = new uint[sectors];
            var perType = new uint[sectors * typeCount];
            for (long s = 0; s < sectors; s++)
            {
                counts[s] = BinaryPrimitives.ReadUInt32LittleEndian(raw[o..]);
                pinned[s] = BinaryPrimitives.ReadUInt32LittleEndian(raw[(o + 4)..]);
                essential[s] = BinaryPrimitives.ReadUInt32LittleEndian(raw[(o + 8)..]);
                o += 12;
                for (int t = 0; t < typeCount; t++)
                {
                    perType[s * typeCount + t] = BinaryPrimitives.ReadUInt32LittleEndian(raw[o..]);
                    o += 4;
                }
            }
            stats = new PlacementSectorStats
            {
                SectorsX = (int)sx,
                SectorsZ = (int)sz,
                OriginX = originX,
                OriginZ = originZ,
                SectorMeters = sectorMeters > 0 ? sectorMeters : 128.0f,
                Types = types,
                Counts = counts,
                Pinned = pinned,
                Essential = essential,
                PerType = perType,
            };
            return true;
        }

        /// <summary>raw を組む(テストの合成入力。native と同じレイアウト)。</summary>
        public static byte[] WriteRaw(int sectorsX, int sectorsZ, float originX, float originZ, float sectorMeters,
            IReadOnlyList<PlacementStatsType> types, IReadOnlyList<uint> counts, IReadOnlyList<uint> pinned, IReadOnlyList<uint> essential, IReadOnlyList<uint> perType)
        {
            int sectors = sectorsX * sectorsZ;
            var bytes = new byte[32 + types.Count * 28 + sectors * (3 + types.Count) * 4];
            Span<byte> b = bytes;
            BinaryPrimitives.WriteUInt32LittleEndian(b, Magic);
            BinaryPrimitives.WriteUInt32LittleEndian(b[4..], 1);
            BinaryPrimitives.WriteUInt32LittleEndian(b[8..], (uint)sectorsX);
            BinaryPrimitives.WriteUInt32LittleEndian(b[12..], (uint)sectorsZ);
            BinaryPrimitives.WriteUInt32LittleEndian(b[16..], (uint)types.Count);
            BinaryPrimitives.WriteSingleLittleEndian(b[20..], originX);
            BinaryPrimitives.WriteSingleLittleEndian(b[24..], originZ);
            BinaryPrimitives.WriteSingleLittleEndian(b[28..], sectorMeters);
            int o = 32;
            foreach (PlacementStatsType t in types)
            {
                BinaryPrimitives.WriteUInt64LittleEndian(b[o..], t.MeshId.Low);
                BinaryPrimitives.WriteUInt64LittleEndian(b[(o + 8)..], t.MeshId.High);
                BinaryPrimitives.WriteUInt32LittleEndian(b[(o + 16)..], (uint)t.LayerIndex);
                BinaryPrimitives.WriteUInt32LittleEndian(b[(o + 20)..], (uint)t.SpeciesIndex);
                BinaryPrimitives.WriteUInt32LittleEndian(b[(o + 24)..], t.Flags);
                o += 28;
            }
            for (int s = 0; s < sectors; s++)
            {
                BinaryPrimitives.WriteUInt32LittleEndian(b[o..], counts[s]);
                BinaryPrimitives.WriteUInt32LittleEndian(b[(o + 4)..], pinned[s]);
                BinaryPrimitives.WriteUInt32LittleEndian(b[(o + 8)..], essential[s]);
                o += 12;
                for (int t = 0; t < types.Count; t++)
                {
                    BinaryPrimitives.WriteUInt32LittleEndian(b[o..], perType[s * types.Count + t]);
                    o += 4;
                }
            }
            return bytes;
        }

        /// <summary>焼き product から統計を読む(native)。失敗は null。</summary>
        public static PlacementSectorStats? FromProduct(string productPath)
        {
            if (!NativePlacementBake.IsAvailable(out _) || !File.Exists(productPath))
            {
                return null;
            }
            string tempDir = Path.Combine(EditorPaths.HasProject ? EditorPaths.IntermediateDir : Path.GetTempPath(), "Placement");
            Directory.CreateDirectory(tempDir);
            string rawPath = Path.Combine(tempDir, Path.GetFileNameWithoutExtension(productPath) + ".stats");
            if (NativePlacementBake.ZenWritePlacementSectorStats(productPath, rawPath) != 0 || !File.Exists(rawPath))
            {
                return null;
            }
            return TryParse(File.ReadAllBytes(rawPath), out PlacementSectorStats stats) ? stats : null;
        }
    }
}
