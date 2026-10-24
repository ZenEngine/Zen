using System;
using System.Buffers.Binary;
using System.Collections.Generic;
using System.IO;
using Xunit;
using ZenEditor.Core.Assets;
using ZenEditor.Placement.Compile;
using ZenEditor.Placement.Recipe;
using ZenEditor.Primitives;

namespace ZenEditor.Tests.Placement
{
    /// <summary>
    /// 'PLCD' product の C# 読み手(PlacementProductReader)と焼きの副作用 raw(.occupancy / .rootpatches)の固定。
    /// product は native PlacementProduct.h のレイアウトをここで手書きした小さな書き手で作る(1 セクタ・2 個体)。
    /// レイアウト定数(root 64 B / sector 64 B / type 32 B / exact 32 B / id 16 B / instance 16 B)が native と一致することが前提。
    /// </summary>
    public class PlacementProductReaderTests
    {
        private static int F(float v) => PlacementQuantize.ToFixed(v);

        private sealed record TestInstance(ulong CandidateId, ulong ParentId, uint ParentIndex, ushort Layer, ushort Viability, uint Species, byte Depth,
            float X, float Y, float Z, float Scale, byte Type, byte Flags, ushort Seed, uint Rotation);

        /// <summary>ZPRB blob + bulk(chunk 0 = instance / 1 = id / 2 = exact)を組む。</summary>
        private static (byte[] Blob, List<byte[]> Bulks) BuildProduct(float originX, float originY, float originZ, AssetId terrain, IReadOnlyList<TestInstance> instances)
        {
            const int header = 16, root = 64, type = 32, sector = 64;
            int typesOffset = header + root;
            int sectorsOffset = typesOffset + type;
            int total = sectorsOffset + sector;
            var blob = new byte[total];
            Span<byte> b = blob;
            BinaryPrimitives.WriteUInt32LittleEndian(b, PlacementProductReader.BlobMagic);
            BinaryPrimitives.WriteUInt32LittleEndian(b[4..], 0x5040C637u); // productVersion(読み手は検証しない)
            BinaryPrimitives.WriteUInt32LittleEndian(b[8..], root);
            BinaryPrimitives.WriteUInt32LittleEndian(b[12..], (uint)total);
            Span<byte> r = b.Slice(header, root);
            BinaryPrimitives.WriteSingleLittleEndian(r, originX);
            BinaryPrimitives.WriteSingleLittleEndian(r[4..], originY);
            BinaryPrimitives.WriteSingleLittleEndian(r[8..], originZ);
            BinaryPrimitives.WriteSingleLittleEndian(r[12..], 128.0f);
            BinaryPrimitives.WriteUInt32LittleEndian(r[16..], 1); // sectorsX
            BinaryPrimitives.WriteUInt32LittleEndian(r[20..], 1); // sectorsZ
            BinaryPrimitives.WriteUInt32LittleEndian(r[24..], (uint)typesOffset);
            BinaryPrimitives.WriteUInt32LittleEndian(r[28..], 1);
            BinaryPrimitives.WriteUInt32LittleEndian(r[32..], (uint)sectorsOffset);
            BinaryPrimitives.WriteUInt32LittleEndian(r[36..], 1);
            BinaryPrimitives.WriteUInt64LittleEndian(r[40..], terrain.Low);
            BinaryPrimitives.WriteUInt64LittleEndian(r[48..], terrain.High);
            BinaryPrimitives.WriteUInt32LittleEndian(r[56..], 7); // seed
            BinaryPrimitives.WriteUInt32LittleEndian(r[60..], 1); // layerCount
            Span<byte> t = b.Slice(typesOffset, type);
            BinaryPrimitives.WriteUInt64LittleEndian(t, 0x1111);
            BinaryPrimitives.WriteUInt64LittleEndian(t[8..], 0x2222);
            BinaryPrimitives.WriteUInt32LittleEndian(t[16..], 0); // layerIndex
            BinaryPrimitives.WriteUInt32LittleEndian(t[20..], 0); // speciesIndex
            BinaryPrimitives.WriteUInt32LittleEndian(t[24..], 1); // flags
            Span<byte> s = b.Slice(sectorsOffset, sector);
            BinaryPrimitives.WriteInt32LittleEndian(s, 0);
            BinaryPrimitives.WriteInt32LittleEndian(s[4..], 0);
            BinaryPrimitives.WriteUInt32LittleEndian(s[8..], 0);  // instanceChunk
            BinaryPrimitives.WriteUInt32LittleEndian(s[12..], 1); // idChunk
            BinaryPrimitives.WriteUInt32LittleEndian(s[16..], (uint)instances.Count);
            BinaryPrimitives.WriteSingleLittleEndian(s[20..], 1.0f);
            BinaryPrimitives.WriteSingleLittleEndian(s[24..], 10.0f);
            BinaryPrimitives.WriteUInt32LittleEndian(s[52..], 0xAABBCCDDu); // inputHashLow
            BinaryPrimitives.WriteUInt32LittleEndian(s[56..], 0x00112233u); // inputHashHigh
            BinaryPrimitives.WriteUInt32LittleEndian(s[60..], 2); // exactChunk

            var inst = new byte[instances.Count * 16];
            var ids = new byte[instances.Count * 16];
            var exact = new byte[instances.Count * 32];
            for (int i = 0; i < instances.Count; i++)
            {
                TestInstance x = instances[i];
                Span<byte> q = inst.AsSpan(i * 16, 16);
                q[0] = x.Type;
                q[1] = x.Flags;
                BinaryPrimitives.WriteUInt16LittleEndian(q[10..], x.Seed);
                BinaryPrimitives.WriteUInt32LittleEndian(q[12..], x.Rotation);
                Span<byte> d = ids.AsSpan(i * 16, 16);
                BinaryPrimitives.WriteUInt64LittleEndian(d, x.CandidateId);
                BinaryPrimitives.WriteUInt32LittleEndian(d[8..], x.ParentIndex);
                BinaryPrimitives.WriteUInt16LittleEndian(d[12..], x.Layer);
                BinaryPrimitives.WriteUInt16LittleEndian(d[14..], x.Viability);
                Span<byte> e = exact.AsSpan(i * 32, 32);
                BinaryPrimitives.WriteUInt64LittleEndian(e, x.ParentId);
                BinaryPrimitives.WriteInt32LittleEndian(e[8..], F(x.X));
                BinaryPrimitives.WriteInt32LittleEndian(e[12..], F(x.Y));
                BinaryPrimitives.WriteInt32LittleEndian(e[16..], F(x.Z));
                BinaryPrimitives.WriteInt32LittleEndian(e[20..], F(x.Scale));
                BinaryPrimitives.WriteUInt32LittleEndian(e[24..], x.Species);
                e[28] = x.Depth;
            }
            return (blob, new List<byte[]> { inst, ids, exact });
        }

        private static readonly TestInstance[] s_instances =
        {
            new(0x0123456789ABCDEFul, 0, 0xFFFFFFFFu, 0, 900, 0, 0, 10.5f, 2.25f, 20.0f, 1.0f, 0, 1, 42, 0xC0000123u),
            new(0xFEDCBA9876543210ul, 0x0123456789ABCDEFul, 0, 0, 300, 1, 1, 100.0f, 30.0f, 200.0f, 1.5f, 0, 0, 7, 0x40000456u),
        };

        [Fact]
        public void ReadsRootSectorsAndInstances_FromBlobAndBulks()
        {
            var terrain = new AssetId(0xAAAA, 0xBBBB);
            (byte[] blob, List<byte[]> bulks) = BuildProduct(-64.0f, 0.0f, -64.0f, terrain, s_instances);
            PlacementProductData data = PlacementProductReader.Read(blob, i => bulks[(int)i]);

            Assert.Equal(-64.0f, data.OriginX);
            Assert.Equal(128.0f, data.SectorSize);
            Assert.Equal(1u, data.SectorsX);
            Assert.Equal(terrain, data.TerrainId);
            Assert.Equal(7u, data.Seed);
            Assert.Equal(1u, data.LayerCount);
            Assert.Single(data.Types);
            Assert.Equal(new AssetId(0x1111, 0x2222), data.Types[0].MeshId);
            PlacementProductSector sector = Assert.Single(data.Sectors);
            Assert.Equal(0x00112233AABBCCDDul, sector.InputHash);
            Assert.Equal(2, sector.Instances.Count);

            PlacementProductInstance a = sector.Instances[0], b = sector.Instances[1];
            Assert.Equal(0x0123456789ABCDEFul, a.CandidateId);
            Assert.Equal(10.5f, a.X);
            Assert.Equal(2.25f, a.Y);
            Assert.Equal(20.0f, a.Z);
            Assert.Equal(1.0f, a.Scale);
            Assert.Equal(42, a.Seed);
            Assert.Equal(0xC0000123u, a.Rotation);
            Assert.Equal((byte)1, a.Flags);
            Assert.Equal(900, a.Viability);
            Assert.Equal(0xFFFFFFFFu, a.ParentIndex);
            Assert.Equal(0x0123456789ABCDEFul, b.ParentId);
            Assert.Equal(0u, b.ParentIndex);
            Assert.Equal(1u, b.SpeciesIndex);
            Assert.Equal((byte)1, b.Depth);
            Assert.Equal(1.5f, b.Scale);
        }

        [Fact]
        public void FindNearest_UsesWorldPosition_AndFindById()
        {
            (byte[] blob, List<byte[]> bulks) = BuildProduct(-64.0f, 0.0f, -64.0f, AssetId.New(), s_instances);
            PlacementProductData data = PlacementProductReader.Read(blob, i => bulks[(int)i]);
            // 個体 b は地形原点基準 (100,30,200) = ワールド (36,30,136)。
            PlacementProductInstance? nearest = data.FindNearest(37.0f, 30.0f, 135.0f, out float distance);
            Assert.NotNull(nearest);
            Assert.Equal(0xFEDCBA9876543210ul, nearest!.CandidateId);
            Assert.Equal(MathF.Sqrt(2.0f), distance, 4);
            Assert.Equal(0x0123456789ABCDEFul, data.FindNearest(-60.0f, 0.0f, -40.0f, out _)!.CandidateId);
            Assert.Equal(1u, data.FindById(0xFEDCBA9876543210ul)!.SpeciesIndex);
            Assert.Null(data.FindById(1));
        }

        [Fact]
        public void ReadsFromAssetFile_ViaBulkApi()
        {
            (byte[] blob, List<byte[]> bulks) = BuildProduct(0.0f, 0.0f, 0.0f, AssetId.New(), s_instances);
            string dir = Path.Combine(Path.GetTempPath(), "ZenPlcd_" + Guid.NewGuid().ToString("N"));
            Directory.CreateDirectory(dir);
            try
            {
                string path = Path.Combine(dir, "L_Placement.znasset");
                var header = new AssetFileHeader { AssetId = AssetId.New(), AssetTypeId = PlacementProductReader.AssetTypeId, IsProduct = true };
                File.WriteAllBytes(path, AssetFile.ToBytes(header, blob, bulks));
                PlacementProductData data = PlacementProductReader.Read(path);
                Assert.Equal(2, data.Sectors[0].Instances.Count);
                Assert.Equal(100.0f, data.Sectors[0].Instances[1].X);

                // 型が違うファイルは拒否
                string other = Path.Combine(dir, "Other.znasset");
                File.WriteAllBytes(other, AssetFile.ToBytes(new AssetFileHeader { AssetId = AssetId.New(), AssetTypeId = new AssetTypeId(1), IsProduct = true }, blob, bulks));
                Assert.Throws<InvalidDataException>(() => PlacementProductReader.Read(other));
            }
            finally
            {
                Directory.Delete(dir, recursive: true);
            }
        }

        [Fact]
        public void RejectsBrokenBlob()
        {
            (byte[] blob, List<byte[]> bulks) = BuildProduct(0.0f, 0.0f, 0.0f, AssetId.New(), s_instances);
            byte[] badMagic = (byte[])blob.Clone();
            badMagic[0] ^= 0xFF;
            Assert.Throws<InvalidDataException>(() => PlacementProductReader.Read(badMagic, i => bulks[(int)i]));
            byte[] shortExact = (byte[])blob.Clone();
            Assert.Throws<InvalidDataException>(() => PlacementProductReader.Read(shortExact, i => i == 2 ? new byte[16] : bulks[(int)i]));
        }

        // ---- 副作用 raw ----

        [Fact]
        public void RootPatches_RoundtripRaw()
        {
            var patches = new List<PlacementRootPatch>
            {
                new(10.5f, 20.25f, 2.0f, 0.3f, 0),
                new(-3.0f, 7.0f, 1.25f, -0.1f, 2),
            };
            byte[] raw = PlacementBakeSideEffects.WriteRootPatches(patches);
            Assert.Equal(4 + 2 * PlacementBakeSideEffects.RootPatchRecordSize, raw.Length);
            Assert.Equal(patches, PlacementBakeSideEffects.ParseRootPatches(raw));
            Assert.Empty(PlacementBakeSideEffects.ParseRootPatches(new byte[4]));
            Assert.Throws<InvalidDataException>(() => PlacementBakeSideEffects.ParseRootPatches(raw.AsSpan(0, raw.Length - 1).ToArray()));
        }

        [Fact]
        public void Occupancy_ParsesHeader_AndFitsTerrainSource()
        {
            // 1 セクタ = 129² の 1 m 格子。ソース 257²(0.5 m)なら ceil(257/2) = 129 で一致。
            const uint w = 129, h = 129;
            var raw = new byte[8 + w * h];
            BinaryPrimitives.WriteUInt32LittleEndian(raw, w);
            BinaryPrimitives.WriteUInt32LittleEndian(raw.AsSpan(4), h);
            raw[8 + 5 * w + 7] = 255;
            byte[] grid = PlacementBakeSideEffects.ParseOccupancy(raw, out uint ow, out uint oh);
            Assert.Equal(w, ow);
            Assert.Equal(h, oh);
            Assert.Equal(w * h, (uint)grid.Length);
            Assert.Equal(255, grid[5 * w + 7]);
            Assert.True(PlacementBakeSideEffects.OccupancyFitsTerrain(129, 129, 257, 257));
            Assert.True(PlacementBakeSideEffects.OccupancyFitsTerrain(128, 128, 256, 256)); // floor 経路
            Assert.False(PlacementBakeSideEffects.OccupancyFitsTerrain(129, 129, 512, 512));
            Assert.False(PlacementBakeSideEffects.OccupancyFitsTerrain(129, 129, 0, 0));
            Assert.Throws<InvalidDataException>(() => PlacementBakeSideEffects.ParseOccupancy(raw.AsSpan(0, raw.Length - 1).ToArray(), out _, out _));
        }

        [Fact]
        public void PackYawDegrees_MatchesSmallestThreeLayout()
        {
            // yaw 0 = 恒等四元数 (0,0,0,1): 最大成分 w(index 3)、残り 3 成分 0。
            Assert.Equal(3u << 30, PlacementBakeSideEffects.PackYawDegrees(0.0f));
            // yaw 180 = (0,1,0,0): 最大成分 y(index 1)、残り 0。
            Assert.Equal(1u << 30, PlacementBakeSideEffects.PackYawDegrees(180.0f));
            // yaw 60 = (0, sin30, 0, cos30): 最大成分 w(index 3)、残りは index 昇順で x@0, y@10, z@20。y = 0.5/(1/√2)×511 = 361.3 → 361。
            uint q = PlacementBakeSideEffects.PackYawDegrees(60.0f);
            Assert.Equal(3u, q >> 30);
            Assert.Equal(0u, q & 0x3FFu);
            Assert.Equal(361u, (q >> 10) & 0x3FFu);
            Assert.Equal(0u, (q >> 20) & 0x3FFu);
            // 負の yaw = y が負 → 最大成分 w は正なので flip なし、y は負の 10 bit(2 の補数を 0x3FF でマスク)。
            uint n = PlacementBakeSideEffects.PackYawDegrees(-60.0f);
            Assert.Equal(unchecked((uint)-361) & 0x3FFu, (n >> 10) & 0x3FFu);
        }
    }
}
