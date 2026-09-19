// 焼き込み配置の乱数 = 整数ハッシュ(native <c>ZnPlacementCook/PlacementHash.h</c> の逐語的移植)。
// このファイルは int/long/uint/ulong だけで閉じる(float/double 禁止 = 決定経路。§6.2)。
using System;

namespace ZenEditor.Placement.Reference
{
    /// <summary>候補 ID・乱数・値ノイズ。既知値は PlacementDeterminismTest.cpp と一致させる。</summary>
    public static class PlacementHash
    {
        private const ulong Golden = 0x9E3779B97F4A7C15ul;

        /// <summary>64bit ミキサ(splitmix64 の finalizer)。</summary>
        public static ulong Mix64(ulong v)
        {
            unchecked
            {
                v += Golden;
                v = (v ^ (v >> 30)) * 0xBF58476D1CE4E5B9ul;
                v = (v ^ (v >> 27)) * 0x94D049BB133111EBul;
                return v ^ (v >> 31);
            }
        }

        public static ulong HashCombine(ulong seed, ulong v)
        {
            unchecked
            {
                return Mix64(seed ^ (v + Golden + (seed << 6) + (seed >> 2)));
            }
        }

        /// <summary>候補 ID(§6.5)。layerGuid は native Guid { low, high } と同じ 2×u64。parentId = 0 は根。</summary>
        public static ulong MakeCandidateId(ulong layerGuidLow, ulong layerGuidHigh, uint latticeVersion, uint originSector,
            uint cellIndex, uint attempt, ulong parentId)
        {
            ulong h = HashCombine(layerGuidLow, layerGuidHigh);
            h = HashCombine(h, latticeVersion);
            h = HashCombine(h, originSector);
            h = HashCombine(h, cellIndex);
            h = HashCombine(h, attempt);
            h = HashCombine(h, parentId);
            return h == 0 ? 1 : h; // 0 は「根(親なし)」の番兵
        }

        /// <summary>候補 ID と salt から 32bit。</summary>
        public static uint RandomU32(ulong id, uint salt) => (uint)(HashCombine(id, salt) >> 32);

        /// <summary>[0, 1) の Q16.16。</summary>
        public static int RandomFixed01(ulong id, uint salt) => (int)(RandomU32(id, salt) >> 16);

        /// <summary>[lo, hi] の Q16.16。</summary>
        public static int RandomFixedRange(ulong id, uint salt, int lo, int hi) =>
            PlacementFixed.Lerp(lo, hi, RandomFixed01(id, salt));

        /// <summary>値ノイズ(格子ハッシュ + 固定小数 smoothstep 双一次)。x, z = 格子単位(Q16.16)。戻り値 0..1。</summary>
        public static int ValueNoise(int x, int z, uint seed)
        {
            int ix = PlacementFixed.Floor(x), iz = PlacementFixed.Floor(z);
            int fx = PlacementFixed.Smoothstep(PlacementFixed.Frac(x));
            int fz = PlacementFixed.Smoothstep(PlacementFixed.Frac(z));
            int n00 = Lattice(seed, ix, iz), n10 = Lattice(seed, ix + 1, iz);
            int n01 = Lattice(seed, ix, iz + 1), n11 = Lattice(seed, ix + 1, iz + 1);
            return PlacementFixed.Lerp(PlacementFixed.Lerp(n00, n10, fx), PlacementFixed.Lerp(n01, n11, fx), fz);
        }

        private static int Lattice(uint seed, int gx, int gz)
        {
            ulong h = HashCombine(seed, unchecked((uint)gx));
            h = HashCombine(h, unchecked((uint)gz));
            return (int)((h >> 48) & 0xFFFF); // 0..65535 ≈ [0,1)
        }
    }
}
