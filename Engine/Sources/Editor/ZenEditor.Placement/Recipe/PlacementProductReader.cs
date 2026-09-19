using System;
using System.Buffers.Binary;
using System.Collections.Generic;
using System.IO;
using ZenEditor.Core.Assets;
using ZenEditor.Placement.Compile;
using ZenEditor.Primitives;

namespace ZenEditor.Placement.Recipe
{
    /// <summary>product の型テーブル 1 行(native PlacementTypeRecord 32 B)。</summary>
    public sealed record PlacementProductType(AssetId MeshId, uint LayerIndex, uint SpeciesIndex, uint Flags);

    /// <summary>
    /// 焼かれた個体 1 つ(編集・台帳用)。位置/スケールは厳密チャンク(Q16.16・地形原点基準 m)から復元する。
    /// 16 B の量子化個体からは type/flags/seed/rotation だけを取る(位置の復元には使わない)。
    /// </summary>
    public sealed class PlacementProductInstance
    {
        public ulong CandidateId { get; init; }
        public ulong ParentId { get; init; }
        public uint ParentIndex { get; init; }
        public ushort LayerIndex { get; init; }
        public ushort Viability { get; init; }
        public uint SpeciesIndex { get; init; }
        public byte Depth { get; init; }
        public int SectorX { get; init; }
        public int SectorZ { get; init; }
        /// <summary>地形原点基準 m(product の origin を足すとワールド)。</summary>
        public float X { get; init; }
        public float Y { get; init; }
        public float Z { get; init; }
        public float Scale { get; init; } = 1.0f;
        public byte TypeIndex { get; init; }
        public byte Flags { get; init; }
        public ushort Seed { get; init; }
        /// <summary>smallest-three で詰めた回転(native と同じ bit 列。台帳へそのまま運ぶ)。</summary>
        public uint Rotation { get; init; }
    }

    /// <summary>セクタ 1 つ(native PlacementSectorRecord 64 B)。</summary>
    public sealed class PlacementProductSector
    {
        public int SectorX { get; init; }
        public int SectorZ { get; init; }
        public uint InstanceChunk { get; init; }
        public uint IdChunk { get; init; }
        public uint ExactChunk { get; init; }
        public uint InstanceCount { get; init; }
        public float MinY { get; init; }
        public float RangeY { get; init; }
        public ulong InputHash { get; init; }
        public List<PlacementProductInstance> Instances { get; } = new();
    }

    /// <summary>'PLCD' product 全体(root + セクタ + 個体)。</summary>
    public sealed class PlacementProductData
    {
        public float OriginX { get; init; }
        public float OriginY { get; init; }
        public float OriginZ { get; init; }
        public float SectorSize { get; init; } = 128.0f;
        public uint SectorsX { get; init; }
        public uint SectorsZ { get; init; }
        public AssetId TerrainId { get; init; }
        public uint Seed { get; init; }
        public uint LayerCount { get; init; }
        public List<PlacementProductType> Types { get; } = new();
        public List<PlacementProductSector> Sectors { get; } = new();

        public IEnumerable<PlacementProductInstance> AllInstances()
        {
            foreach (PlacementProductSector sector in Sectors)
            {
                foreach (PlacementProductInstance instance in sector.Instances)
                {
                    yield return instance;
                }
            }
        }

        /// <summary>ワールド座標(m)に最も近い個体(XZY ユークリッド)。個体が無ければ null。</summary>
        public PlacementProductInstance? FindNearest(float worldX, float worldY, float worldZ, out float distance)
        {
            PlacementProductInstance? best = null;
            float bestSq = float.MaxValue;
            foreach (PlacementProductInstance instance in AllInstances())
            {
                float dx = OriginX + instance.X - worldX;
                float dy = OriginY + instance.Y - worldY;
                float dz = OriginZ + instance.Z - worldZ;
                float sq = dx * dx + dy * dy + dz * dz;
                if (sq < bestSq)
                {
                    bestSq = sq;
                    best = instance;
                }
            }
            distance = best == null ? float.PositiveInfinity : MathF.Sqrt(bestSq);
            return best;
        }

        public PlacementProductInstance? FindById(ulong candidateId)
        {
            foreach (PlacementProductInstance instance in AllInstances())
            {
                if (instance.CandidateId == candidateId)
                {
                    return instance;
                }
            }
            return null;
        }
    }

    /// <summary>
    /// 'PLCD' product(native PlacementProduct.h)の C# 読み手。ZPRB blob(header 16 B + root 64 B + tail)と
    /// bulk チャンク(instance 16 B / id 16 B / exact 32 B)を AssetFile の bulk API で読む。書き手は焼きホストだけ。
    /// レイアウトは PlacementProduct.h の宣言と 1:1(HeaderTool が native 側の offset を固定している)。
    /// </summary>
    public static class PlacementProductReader
    {
        public const uint BlobMagic = 0x42525A50u; // 'ZPRB'
        // 焼き結果 product の型 ID(C++ ResPlacedInstances の ZN_ASSET_TYPE と同じ正典型名)。
        public static readonly AssetTypeId AssetTypeId = AssetTypeId.Hash("Zen.PlacedInstances");
        public const int BlobHeaderSize = 16;
        public const int RootSize = 64;
        public const int TypeRecordSize = 32;
        public const int SectorRecordSize = 64;
        public const int InstanceSize = 16;
        public const int IdSize = 16;
        public const int ExactSize = 32;
        public const uint InvalidChunk = 0xFFFFFFFFu;

        /// <summary>ファイルから読む。product でない/壊れていれば InvalidDataException。</summary>
        public static PlacementProductData Read(string path)
        {
            if (!AssetFile.TryReadHeader(path, out AssetFileHeader header))
            {
                throw new InvalidDataException($"Not an asset file: {path}");
            }
            if (header.AssetTypeId != AssetTypeId)
            {
                throw new InvalidDataException($"Not a placement product ('PLCD'): {path}");
            }
            byte[] payload = AssetFile.ReadPayload(path, header);
            return Read(payload, chunk => chunk < header.BulkChunks.Count ? AssetFile.ReadBulkChunk(path, header.BulkChunks[(int)chunk]) : null);
        }

        /// <summary>blob と bulk 読み関数から読む(テスト/メモリ上の product 用)。</summary>
        public static PlacementProductData Read(ReadOnlySpan<byte> blob, Func<uint, byte[]?> readChunk)
        {
            if (blob.Length < BlobHeaderSize + RootSize)
            {
                throw new InvalidDataException("Placement product blob is too small.");
            }
            uint magic = BinaryPrimitives.ReadUInt32LittleEndian(blob);
            uint rootSize = BinaryPrimitives.ReadUInt32LittleEndian(blob[8..]);
            uint totalSize = BinaryPrimitives.ReadUInt32LittleEndian(blob[12..]);
            if (magic != BlobMagic || rootSize != RootSize || totalSize != (uint)blob.Length)
            {
                throw new InvalidDataException("Placement product blob header mismatch (magic/rootSize/totalSize).");
            }
            ReadOnlySpan<byte> root = blob.Slice(BlobHeaderSize, RootSize);
            uint typesOffset = BinaryPrimitives.ReadUInt32LittleEndian(root[24..]);
            uint typesCount = BinaryPrimitives.ReadUInt32LittleEndian(root[28..]);
            uint sectorsOffset = BinaryPrimitives.ReadUInt32LittleEndian(root[32..]);
            uint sectorsCount = BinaryPrimitives.ReadUInt32LittleEndian(root[36..]);
            var data = new PlacementProductData
            {
                OriginX = BinaryPrimitives.ReadSingleLittleEndian(root),
                OriginY = BinaryPrimitives.ReadSingleLittleEndian(root[4..]),
                OriginZ = BinaryPrimitives.ReadSingleLittleEndian(root[8..]),
                SectorSize = BinaryPrimitives.ReadSingleLittleEndian(root[12..]),
                SectorsX = BinaryPrimitives.ReadUInt32LittleEndian(root[16..]),
                SectorsZ = BinaryPrimitives.ReadUInt32LittleEndian(root[20..]),
                TerrainId = new AssetId(BinaryPrimitives.ReadUInt64LittleEndian(root[40..]), BinaryPrimitives.ReadUInt64LittleEndian(root[48..])),
                Seed = BinaryPrimitives.ReadUInt32LittleEndian(root[56..]),
                LayerCount = BinaryPrimitives.ReadUInt32LittleEndian(root[60..]),
            };

            ReadOnlySpan<byte> types = Tail(blob, typesOffset, typesCount, TypeRecordSize, "types");
            for (int i = 0; i < typesCount; i++)
            {
                ReadOnlySpan<byte> t = types.Slice(i * TypeRecordSize, TypeRecordSize);
                data.Types.Add(new PlacementProductType(
                    new AssetId(BinaryPrimitives.ReadUInt64LittleEndian(t), BinaryPrimitives.ReadUInt64LittleEndian(t[8..])),
                    BinaryPrimitives.ReadUInt32LittleEndian(t[16..]),
                    BinaryPrimitives.ReadUInt32LittleEndian(t[20..]),
                    BinaryPrimitives.ReadUInt32LittleEndian(t[24..])));
            }

            ReadOnlySpan<byte> sectors = Tail(blob, sectorsOffset, sectorsCount, SectorRecordSize, "sectors");
            for (int i = 0; i < sectorsCount; i++)
            {
                ReadOnlySpan<byte> s = sectors.Slice(i * SectorRecordSize, SectorRecordSize);
                var sector = new PlacementProductSector
                {
                    SectorX = BinaryPrimitives.ReadInt32LittleEndian(s),
                    SectorZ = BinaryPrimitives.ReadInt32LittleEndian(s[4..]),
                    InstanceChunk = BinaryPrimitives.ReadUInt32LittleEndian(s[8..]),
                    IdChunk = BinaryPrimitives.ReadUInt32LittleEndian(s[12..]),
                    InstanceCount = BinaryPrimitives.ReadUInt32LittleEndian(s[16..]),
                    MinY = BinaryPrimitives.ReadSingleLittleEndian(s[20..]),
                    RangeY = BinaryPrimitives.ReadSingleLittleEndian(s[24..]),
                    InputHash = BinaryPrimitives.ReadUInt32LittleEndian(s[52..]) | ((ulong)BinaryPrimitives.ReadUInt32LittleEndian(s[56..]) << 32),
                    ExactChunk = BinaryPrimitives.ReadUInt32LittleEndian(s[60..]),
                };
                ReadInstances(sector, readChunk);
                data.Sectors.Add(sector);
            }
            return data;
        }

        private static ReadOnlySpan<byte> Tail(ReadOnlySpan<byte> blob, uint offset, uint count, int elementSize, string what)
        {
            if (count == 0)
            {
                return ReadOnlySpan<byte>.Empty;
            }
            long bytes = (long)count * elementSize;
            if (offset < BlobHeaderSize + RootSize || offset + bytes > blob.Length)
            {
                throw new InvalidDataException($"Placement product span '{what}' is outside the blob.");
            }
            return blob.Slice((int)offset, (int)bytes);
        }

        private static void ReadInstances(PlacementProductSector sector, Func<uint, byte[]?> readChunk)
        {
            if (sector.InstanceCount == 0)
            {
                return;
            }
            if (sector.ExactChunk == InvalidChunk || sector.IdChunk == InvalidChunk)
            {
                throw new InvalidDataException($"Sector ({sector.SectorX},{sector.SectorZ}) has no id/exact chunk (not an editor-readable bake).");
            }
            byte[] exact = readChunk(sector.ExactChunk) ?? throw new InvalidDataException("exact chunk missing");
            byte[] ids = readChunk(sector.IdChunk) ?? throw new InvalidDataException("id chunk missing");
            byte[]? quantized = sector.InstanceChunk != InvalidChunk ? readChunk(sector.InstanceChunk) : null;
            int count = (int)sector.InstanceCount;
            if (exact.Length < count * ExactSize || ids.Length < count * IdSize || (quantized != null && quantized.Length < count * InstanceSize))
            {
                throw new InvalidDataException($"Sector ({sector.SectorX},{sector.SectorZ}) chunk is shorter than instanceCount.");
            }
            for (int i = 0; i < count; i++)
            {
                ReadOnlySpan<byte> e = exact.AsSpan(i * ExactSize, ExactSize);
                ReadOnlySpan<byte> d = ids.AsSpan(i * IdSize, IdSize);
                ReadOnlySpan<byte> q = quantized != null ? quantized.AsSpan(i * InstanceSize, InstanceSize) : ReadOnlySpan<byte>.Empty;
                sector.Instances.Add(new PlacementProductInstance
                {
                    ParentId = BinaryPrimitives.ReadUInt64LittleEndian(e),
                    X = PlacementQuantize.ToFloat(BinaryPrimitives.ReadInt32LittleEndian(e[8..])),
                    Y = PlacementQuantize.ToFloat(BinaryPrimitives.ReadInt32LittleEndian(e[12..])),
                    Z = PlacementQuantize.ToFloat(BinaryPrimitives.ReadInt32LittleEndian(e[16..])),
                    Scale = PlacementQuantize.ToFloat(BinaryPrimitives.ReadInt32LittleEndian(e[20..])),
                    SpeciesIndex = BinaryPrimitives.ReadUInt32LittleEndian(e[24..]),
                    Depth = e[28],
                    CandidateId = BinaryPrimitives.ReadUInt64LittleEndian(d),
                    ParentIndex = BinaryPrimitives.ReadUInt32LittleEndian(d[8..]),
                    LayerIndex = BinaryPrimitives.ReadUInt16LittleEndian(d[12..]),
                    Viability = BinaryPrimitives.ReadUInt16LittleEndian(d[14..]),
                    TypeIndex = q.IsEmpty ? (byte)0 : q[0],
                    Flags = q.IsEmpty ? (byte)0 : q[1],
                    Seed = q.IsEmpty ? (ushort)0 : BinaryPrimitives.ReadUInt16LittleEndian(q[10..]),
                    Rotation = q.IsEmpty ? 0u : BinaryPrimitives.ReadUInt32LittleEndian(q[12..]),
                    SectorX = sector.SectorX,
                    SectorZ = sector.SectorZ,
                });
            }
        }
    }
}
