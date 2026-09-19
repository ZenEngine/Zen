using System;

namespace ZenEditor.WorldPartition.Model
{
    /// <summary>
    /// 地図に重ねる画像(ProceduralLandscape.md §8 viability ヒートマップ)。RGBA 行優先・行 0 = ワールド Z0 側。
    /// ワールド矩形 [X0, X1] × [Z0, Z1] に引き伸ばして描く。
    /// </summary>
    public sealed record MapImageOverlay(string Title, int Width, int Height, byte[] Rgba, double X0, double Z0, double X1, double Z1);

    /// <summary>
    /// 地図に重ねるセクタ格子の値(§8 バジェット地図)。セクタ (sx, sz) = 原点 + (sx, sz) × SectorMeters の正方形。
    /// Values[index] = 着色の値(個体数)、Labels[index] = セクタ内に書く文字(null 可)、Warn[index] = 予算超過(赤枠)。
    /// index = sz × SectorsX + sx。
    /// </summary>
    public sealed record MapSectorOverlay(string Title, int SectorsX, int SectorsZ, double OriginX, double OriginZ, double SectorMeters,
        uint[] Values, string?[] Labels, bool[] Warn)
    {
        public double MaxX => OriginX + SectorsX * SectorMeters;
        public double MaxZ => OriginZ + SectorsZ * SectorMeters;

        public uint MaxValue
        {
            get
            {
                uint max = 0;
                foreach (uint v in Values) max = Math.Max(max, v);
                return max;
            }
        }

        /// <summary>ワールド点 → セクタ(地形の外は false)。</summary>
        public bool TryGetSector(double wx, double wz, out int sx, out int sz, out int index)
        {
            sx = (int)Math.Floor((wx - OriginX) / SectorMeters);
            sz = (int)Math.Floor((wz - OriginZ) / SectorMeters);
            index = sz * SectorsX + sx;
            return SectorMeters > 0 && sx >= 0 && sz >= 0 && sx < SectorsX && sz < SectorsZ && index < Values.Length;
        }
    }

    /// <summary>オーバーレイの色(純関数。描画とテストが共用)。</summary>
    public static class MapOverlayColors
    {
        /// <summary>
        /// セクタ値の色(ARGB)。0 = 透明、最大 = 赤。緑(少)→ 黄 → 赤(多)の区分線形、アルファ 0x70 固定。
        /// </summary>
        public static uint SectorArgb(uint value, uint max)
        {
            if (value == 0 || max == 0)
            {
                return 0;
            }
            double t = Math.Clamp((double)value / max, 0.0, 1.0);
            double r = t < 0.5 ? t * 2.0 : 1.0;
            double g = t < 0.5 ? 1.0 : 1.0 - (t - 0.5) * 2.0;
            byte R = (byte)Math.Round(r * 255), G = (byte)Math.Round(g * 220), B = 40;
            return 0x70000000u | ((uint)R << 16) | ((uint)G << 8) | B;
        }
    }
}
