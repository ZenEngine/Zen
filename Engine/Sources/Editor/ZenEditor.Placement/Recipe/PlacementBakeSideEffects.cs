using System;
using System.Buffers.Binary;
using System.Collections.Generic;
using System.IO;

namespace ZenEditor.Placement.Recipe
{
    /// <summary>根元パッチ 1 つ(native PlacementRootPatch。地形原点基準 m)。</summary>
    public readonly record struct PlacementRootPatch(float X, float Z, float Radius, float Height, uint LayerIndex);

    /// <summary>
    /// 焼きホストが product の脇に書く副作用ファイル(ProceduralLandscape.md §6.3 手順 6)の raw 形式の読み手。
    /// <list type="bullet">
    /// <item><c>&lt;out&gt;.occupancy</c> = u32 w, u32 h, u8[w×h](1 m 格子 = sectorsX·128+1 × sectorsZ·128+1)</item>
    /// <item><c>&lt;out&gt;.rootpatches</c> = u32 count, {f32 x, f32 z, f32 radius, f32 height, u32 layerIndex}×count</item>
    /// </list>
    /// どちらも地形アセットへ書き戻す入力(PlacementOccupancy bulk / Patches 層)= **次の**焼きが読む WorldData になる。
    /// </summary>
    public static class PlacementBakeSideEffects
    {
        public const int RootPatchRecordSize = 20;

        /// <summary>占有 raw を解く。寸法不整合は InvalidDataException。</summary>
        public static byte[] ParseOccupancy(ReadOnlySpan<byte> raw, out uint width, out uint height)
        {
            if (raw.Length < 8)
            {
                throw new InvalidDataException("occupancy raw is shorter than its 8 byte header.");
            }
            width = BinaryPrimitives.ReadUInt32LittleEndian(raw);
            height = BinaryPrimitives.ReadUInt32LittleEndian(raw[4..]);
            long texels = (long)width * height;
            if (texels <= 0 || raw.Length != 8 + texels)
            {
                throw new InvalidDataException($"occupancy raw size mismatch: header {width}x{height}, payload {raw.Length - 8} bytes.");
            }
            return raw[8..].ToArray();
        }

        /// <summary>
        /// 地形の PlacementOccupancy bulk として cooker が受理する寸法(Tools/TerrainCooker main.cpp "PlacementOccupancy"):
        /// ceil(source/2) を優先し、次に floor(source/2)。焼きの (sectors·128+1)² はソースが sectors·256+1 のとき前者に一致する。
        /// </summary>
        public static bool OccupancyFitsTerrain(uint width, uint height, int sourceWidth, int sourceHeight)
        {
            if (sourceWidth <= 0 || sourceHeight <= 0)
            {
                return false;
            }
            uint ceilW = (uint)((sourceWidth + 1) / 2), ceilH = (uint)((sourceHeight + 1) / 2);
            uint floorW = (uint)(sourceWidth / 2), floorH = (uint)(sourceHeight / 2);
            return (width == ceilW && height == ceilH) || (floorW > 0 && floorH > 0 && width == floorW && height == floorH);
        }

        /// <summary>根元パッチ raw を解く。長さ不整合は InvalidDataException。</summary>
        public static List<PlacementRootPatch> ParseRootPatches(ReadOnlySpan<byte> raw)
        {
            if (raw.Length < 4)
            {
                throw new InvalidDataException("rootpatches raw is shorter than its 4 byte count.");
            }
            uint count = BinaryPrimitives.ReadUInt32LittleEndian(raw);
            if (raw.Length != 4 + (long)count * RootPatchRecordSize)
            {
                throw new InvalidDataException($"rootpatches raw size mismatch: count {count}, payload {raw.Length - 4} bytes.");
            }
            var list = new List<PlacementRootPatch>((int)count);
            for (int i = 0; i < count; i++)
            {
                ReadOnlySpan<byte> r = raw.Slice(4 + i * RootPatchRecordSize, RootPatchRecordSize);
                list.Add(new PlacementRootPatch(
                    BinaryPrimitives.ReadSingleLittleEndian(r),
                    BinaryPrimitives.ReadSingleLittleEndian(r[4..]),
                    BinaryPrimitives.ReadSingleLittleEndian(r[8..]),
                    BinaryPrimitives.ReadSingleLittleEndian(r[12..]),
                    BinaryPrimitives.ReadUInt32LittleEndian(r[16..])));
            }
            return list;
        }

        /// <summary>テスト/ツール用の書き手(ホストと同じ raw)。</summary>
        public static byte[] WriteRootPatches(IReadOnlyList<PlacementRootPatch> patches)
        {
            var bytes = new byte[4 + patches.Count * RootPatchRecordSize];
            BinaryPrimitives.WriteUInt32LittleEndian(bytes, (uint)patches.Count);
            for (int i = 0; i < patches.Count; i++)
            {
                Span<byte> r = bytes.AsSpan(4 + i * RootPatchRecordSize, RootPatchRecordSize);
                BinaryPrimitives.WriteSingleLittleEndian(r, patches[i].X);
                BinaryPrimitives.WriteSingleLittleEndian(r[4..], patches[i].Z);
                BinaryPrimitives.WriteSingleLittleEndian(r[8..], patches[i].Radius);
                BinaryPrimitives.WriteSingleLittleEndian(r[12..], patches[i].Height);
                BinaryPrimitives.WriteUInt32LittleEndian(r[16..], patches[i].LayerIndex);
            }
            return bytes;
        }

        /// <summary>
        /// Y 軸回り yaw(度)→ smallest-three 32 bit(native PackSmallestThree と同じ bit 配置: 最大成分 index が bit 30..31、
        /// 残り 3 成分を −1/√2..1/√2 → −511..511 の 10 bit ずつ)。台帳の rotation は入力データなので浮動小数で組んでよい。
        /// </summary>
        public static uint PackYawDegrees(float yawDegrees)
        {
            double half = yawDegrees * Math.PI / 360.0;
            double[] comps = { 0.0, Math.Sin(half), 0.0, Math.Cos(half) };
            int largest = 0;
            for (int i = 1; i < 4; i++)
            {
                if (Math.Abs(comps[i]) > Math.Abs(comps[largest]))
                {
                    largest = i;
                }
            }
            bool flip = comps[largest] < 0;
            const double invSqrt2 = 0.70710678118654752;
            uint packed = (uint)largest << 30;
            int shift = 0;
            for (int i = 0; i < 4; i++)
            {
                if (i == largest)
                {
                    continue;
                }
                double c = Math.Clamp(flip ? -comps[i] : comps[i], -invSqrt2, invSqrt2);
                int v = (int)Math.Round(c / invSqrt2 * 511.0, MidpointRounding.AwayFromZero);
                packed |= ((uint)v & 0x3FFu) << shift;
                shift += 10;
            }
            return packed;
        }
    }
}
