using System;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// セッション外の層の変化をランタイムの base へ足す量(Docs/Design/ProceduralLandscape.md §8.2 (e))。高さ合成は加算
    /// (h = base + Σ α·u·D)なので、層の差分が「前」→「後」に変わったら α·u·(後 − 前) を足せば表示が追従する。
    /// </summary>
    public static class TerrainBaseAdjust
    {
        public const int SectorSamples = 257;

        /// <summary>
        /// セクタ 257² の補正量(m)。<paramref name="before"/>/<paramref name="after"/> はセクタ矩形(cols×rows の int16 LE。
        /// ソース範囲外は含まない)。矩形の外の列/行はセクタの組み立て(cook と同じ edge clamp)と同じく端の値を複製する。
        /// </summary>
        public static float[] BuildSectorOffsets(byte[] before, byte[] after, int cols, int rows, float scale)
        {
            if (cols <= 0 || rows <= 0 || before.Length < cols * rows * 2 || after.Length < cols * rows * 2)
            {
                throw new ArgumentException("矩形の寸法とデータ長が合いません");
            }
            var offsets = new float[SectorSamples * SectorSamples];
            for (int r = 0; r < SectorSamples; r++)
            {
                int sr = Math.Min(r, rows - 1);
                for (int c = 0; c < SectorSamples; c++)
                {
                    int sc = Math.Min(c, cols - 1);
                    int i = (sr * cols + sc) * 2;
                    int b = BitConverter.ToInt16(before, i);
                    int a = BitConverter.ToInt16(after, i);
                    offsets[r * SectorSamples + c] = scale * (a - b);
                }
            }
            return offsets;
        }

        /// <summary>
        /// 層の差分場全体(ソース寸法 int16 LE)× 係数の変化(m / 単位)のセクタ 257²。可視/alpha/単位の切り替えで、層の寄与を
        /// まとめて足し引きするとき(段階 3)。ソース範囲外はセクタの組み立てと同じ edge clamp。
        /// </summary>
        public static float[] BuildSectorOffsetsFromField(byte[] field, int width, int height, int sectorX, int sectorZ, float scaleDelta)
        {
            if (width <= 0 || height <= 0 || field.Length < width * height * 2)
            {
                throw new ArgumentException("差分場の寸法とデータ長が合いません");
            }
            const int quads = SectorSamples - 1;
            var offsets = new float[SectorSamples * SectorSamples];
            for (int r = 0; r < SectorSamples; r++)
            {
                int z = Math.Min(sectorZ * quads + r, height - 1);
                for (int c = 0; c < SectorSamples; c++)
                {
                    int x = Math.Min(sectorX * quads + c, width - 1);
                    offsets[r * SectorSamples + c] = scaleDelta * BitConverter.ToInt16(field, (z * width + x) * 2);
                }
            }
            return offsets;
        }

        /// <summary>全要素が 0 か(送らなくてよい)。</summary>
        public static bool IsZero(float[] offsets) => Array.TrueForAll(offsets, v => v == 0.0f);
    }
}
