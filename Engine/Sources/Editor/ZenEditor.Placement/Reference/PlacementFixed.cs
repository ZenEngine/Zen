// 焼き込み配置の固定小数(Q16.16)参照実装。native <c>ZnPlacementCook/FixedPoint.h</c> の逐語的な整数移植。
// このファイルは int/long/uint/ulong だけで閉じる(float/double 禁止 = 決定経路。§6.2)。
// 値が食い違う変更は「焼き結果の破壊」なので、native 側と同時に直す。
using System;

namespace ZenEditor.Placement.Reference
{
    /// <summary>Q16.16 固定小数(1.0 = 65536)の整数演算。native の同名関数と 1:1。</summary>
    public static class PlacementFixed
    {
        public const int Shift = 16;
        public const int One = 1 << Shift;
        public const int Half = One / 2;
        public const int Max = 0x7FFFFFFF;
        public const int Min = unchecked((int)0x80000000u);
        /// <summary>π(3.14159265 × 65536 = 205887.4 → 205887)。</summary>
        public const int Pi = 205887;
        public const int TwoPi = 411775;
        public const int HalfPi = 102944;

        public static int FromInt(int v) => v << Shift;

        /// <summary>分数から(num/den)。den ≠ 0。</summary>
        public static int FromRatio(long num, long den) => unchecked((int)((num << Shift) / den));

        /// <summary>整数部(床)。</summary>
        public static int Floor(int v) => v >> Shift;

        /// <summary>小数部(0..65535)。</summary>
        public static int Frac(int v) => v & (One - 1);

        public static int Round(int v) => (v + Half) >> Shift;
        public static int Abs(int v) => v < 0 ? -v : v;
        public static int MinOf(int a, int b) => a < b ? a : b;
        public static int MaxOf(int a, int b) => a > b ? a : b;
        public static int Clamp(int v, int lo, int hi) => v < lo ? lo : (v > hi ? hi : v);
        public static int Saturate(int v) => Clamp(v, 0, One);

        /// <summary>乗算(int64 中間・算術シフト = 床)。</summary>
        public static int Mul(int a, int b) => unchecked((int)(((long)a * (long)b) >> Shift));

        /// <summary>除算(int64 中間・0 方向切り捨て)。b == 0 は飽和。</summary>
        public static int Div(int a, int b)
        {
            if (b == 0)
            {
                return a < 0 ? Min : Max;
            }
            long q = ((long)a << Shift) / (long)b;
            return q > Max ? Max : (q < Min ? Min : unchecked((int)q));
        }

        /// <summary>a + (b − a) × t。</summary>
        public static int Lerp(int a, int b, int t) => unchecked(a + Mul(b - a, t));

        /// <summary>3t² − 2t³(t は 0..1 に飽和)。</summary>
        public static int Smoothstep(int t)
        {
            int s = Saturate(t);
            int s2 = Mul(s, s);
            return Mul(s2, FromInt(3) - 2 * s);
        }

        /// <summary>[lo, hi] を [0,1] へ(hi == lo は段差)。</summary>
        public static int InverseLerp(int v, int lo, int hi)
        {
            if (hi == lo)
            {
                return v >= hi ? One : 0;
            }
            return Saturate(Div(unchecked(v - lo), unchecked(hi - lo)));
        }

        /// <summary>整数平方根(床)。</summary>
        public static uint ISqrt64(ulong v)
        {
            ulong r = 0;
            ulong bit = 1ul << 62;
            while (bit > v)
            {
                bit >>= 2;
            }
            while (bit != 0)
            {
                if (v >= r + bit)
                {
                    v -= r + bit;
                    r = (r >> 1) + bit;
                }
                else
                {
                    r >>= 1;
                }
                bit >>= 2;
            }
            return (uint)r;
        }

        /// <summary>√v(v ≥ 0。負は 0)。</summary>
        public static int Sqrt(int v)
        {
            if (v <= 0)
            {
                return 0;
            }
            return unchecked((int)ISqrt64((ulong)v << Shift));
        }

        /// <summary>2 点間の XZ 距離²(int64 Q32.32)。</summary>
        public static long DistSq(int dx, int dz) => (long)dx * dx + (long)dz * dz;

        /// <summary>距離²(Q32.32)と半径(Q16.16)の比較: d² ≤ r²。</summary>
        public static bool Within(long distSq, int radius) => distSq <= (long)radius * radius;

        /// <summary>
        /// sin(x)(x = ラジアン Q16.16)。[0, π/2] へ折り畳み、t = x / (π/2) に対し
        /// sin ≈ 1.5707288 t − 0.6432292 t³ + 0.0727102 t⁵(整数多項式)。
        /// </summary>
        public static int Sin(int x)
        {
            long a = (long)x % TwoPi;
            if (a < 0)
            {
                a += TwoPi;
            }
            bool negate = false;
            if (a >= Pi)
            {
                a -= Pi;
                negate = true;
            }
            if (a > HalfPi)
            {
                a = Pi - a;
            }
            int t = Div((int)a, HalfPi);
            int t2 = Mul(t, t);
            int t3 = Mul(t2, t);
            int t5 = Mul(t3, t2);
            const int c1 = 102940; // 1.5707288
            const int c3 = 42155;  // 0.6432292
            const int c5 = 4765;   // 0.0727102
            int s = Mul(c1, t) - Mul(c3, t3) + Mul(c5, t5);
            s = Clamp(s, 0, One);
            return negate ? -s : s;
        }

        public static int Cos(int x) => Sin(unchecked(x + HalfPi));

        /// <summary>atan2(y, x)(ラジアン Q16.16、−π..π)。r = min/max、atan(r) ≈ r × (π/4 + 0.273 × (1 − r))。</summary>
        public static int Atan2(int y, int x)
        {
            if (x == 0 && y == 0)
            {
                return 0;
            }
            int ax = Abs(x), ay = Abs(y);
            bool swap = ay > ax;
            int r = swap ? Div(ax, ay) : Div(ay, ax); // 0..1
            const int quarterPi = 51472; // π/4
            const int k273 = 17891;      // 0.273
            int a = Mul(r, quarterPi + Mul(k273, One - r));
            if (swap)
            {
                a = HalfPi - a;
            }
            if (x < 0)
            {
                a = Pi - a;
            }
            return y < 0 ? -a : a;
        }

        /// <summary>0..1 → u16(丸め = +0.5 切り捨て)。</summary>
        public static ushort ToU16Norm(int v)
        {
            int s = Saturate(v);
            return (ushort)(((long)s * 65535 + Half) >> Shift);
        }

        public static int FromU16Norm(ushort v) => unchecked((int)(((long)v << Shift) / 65535));

        public static int FromU8Norm(byte v) => unchecked((int)(((long)v << Shift) / 255));

        /// <summary>
        /// Q16.16 → IEEE half のビット列(整数演算のみ。丸め = 切り捨て(0 方向))。範囲外は ±65504 に飽和。
        /// </summary>
        public static ushort ToHalfBits(int v)
        {
            if (v == 0)
            {
                return 0;
            }
            ushort sign = (ushort)(v < 0 ? 0x8000u : 0u);
            ulong mag = (ulong)(v < 0 ? -(long)v : (long)v); // Q16.16
            int msb = 63;
            while (msb > 0 && ((mag >> msb) & 1ul) == 0)
            {
                --msb;
            }
            int exponent = msb - Shift; // 2^exponent ≤ |v|
            if (exponent > 15)
            {
                return (ushort)(sign | 0x7BFFu); // 65504
            }
            if (exponent >= -14)
            {
                // 正規化数: 仮数 10 bit = mag の msb 直下 10 bit(切り捨て)
                uint mant = (uint)(msb >= 10 ? (mag >> (msb - 10)) & 0x3FFu : (mag << (10 - msb)) & 0x3FFu);
                return (ushort)(sign | ((uint)(exponent + 15) << 10) | mant);
            }
            // 非正規化: 2^-24 単位(Q16.16 の 1 LSB = 2^-16 = 2^8 単位 → 左 8 bit)
            ulong sub = mag << (24 - Shift);
            return (ushort)(sign | (uint)(sub > 0x3FFu ? 0x3FFu : sub));
        }
    }
}
