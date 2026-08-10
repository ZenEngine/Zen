using System;

namespace ZenEditor.Image
{
    /// <summary>
    /// アセットのサムネイル。RGBA8 ソースをアスペクト維持で縮小(面積平均。拡大はしない)し、
    /// <b>baseline JPEG</b> にエンコードして返す。長辺が <see cref="DefaultMaxSize"/> になるよう収める。
    /// .znasset の Thumbnail セクションへ JPEG バイト列をそのまま格納する。表示側は Skia/Avalonia が読む。
    /// </summary>
    public static class Thumbnail
    {
        /// <summary>長辺の最大サイズ(アスペクト維持で長い方をこれに合わせる)。</summary>
        public const int DefaultMaxSize = 256;

        /// <summary>JPEG 品質(0..100)。</summary>
        public const int DefaultQuality = 80;

        // 透明部分の背面に敷くチェッカーボード(落ち着いたグレー2色・sRGB)。
        private const byte CheckerLight = 0x68;
        private const byte CheckerDark = 0x54;

        /// <summary>RGBA8 ソースから、アスペクト維持で長辺 <paramref name="maxSize"/> の JPEG サムネイルを作る。
        /// JPEG はアルファを持てないため、透明部分はチェッカーボード背景へ合成する。</summary>
        public static byte[] FromRgba(byte[] sourceRgba, int sourceWidth, int sourceHeight,
            int maxSize = DefaultMaxSize, int quality = DefaultQuality)
        {
            Resize(sourceRgba, sourceWidth, sourceHeight, maxSize, out int dw, out int dh, out byte[] pixels);
            CompositeOverCheckerboard(pixels, dw, dh);
            return JpegEncoder.EncodeRgba(pixels, dw, dh, quality);
        }

        /// <summary>アルファをチェッカーボード背景へ合成する(in-place)。不透明ピクセルは変化しない。</summary>
        public static void CompositeOverCheckerboard(byte[] rgba, int width, int height)
        {
            int cell = Math.Max(4, Math.Max(width, height) / 16);
            for (int y = 0; y < height; y++)
            {
                for (int x = 0; x < width; x++)
                {
                    int i = (y * width + x) * 4;
                    int a = rgba[i + 3];
                    if (a == 255)
                    {
                        continue;
                    }
                    byte bg = ((x / cell + y / cell) & 1) == 0 ? CheckerLight : CheckerDark;
                    rgba[i] = (byte)((rgba[i] * a + bg * (255 - a)) / 255);
                    rgba[i + 1] = (byte)((rgba[i + 1] * a + bg * (255 - a)) / 255);
                    rgba[i + 2] = (byte)((rgba[i + 2] * a + bg * (255 - a)) / 255);
                    rgba[i + 3] = 255;
                }
            }
        }

        // アスペクト維持で長辺を maxSize に収める面積平均ダウンサンプル(拡大はしない)。
        private static void Resize(byte[] src, int sw, int sh, int maxSize, out int dw, out int dh, out byte[] dst)
        {
            double scale = Math.Min((double)maxSize / sw, (double)maxSize / sh);
            if (scale > 1.0)
            {
                scale = 1.0;
            }
            dw = Math.Max(1, (int)Math.Round(sw * scale));
            dh = Math.Max(1, (int)Math.Round(sh * scale));
            dst = new byte[dw * dh * 4];

            for (int y = 0; y < dh; y++)
            {
                int sy0 = (int)((long)y * sh / dh);
                int sy1 = Math.Min(sh, Math.Max(sy0 + 1, (int)((long)(y + 1) * sh / dh)));
                for (int x = 0; x < dw; x++)
                {
                    int sx0 = (int)((long)x * sw / dw);
                    int sx1 = Math.Min(sw, Math.Max(sx0 + 1, (int)((long)(x + 1) * sw / dw)));

                    long r = 0, g = 0, b = 0, a = 0;
                    int n = 0;
                    for (int yy = sy0; yy < sy1; yy++)
                    {
                        int row = yy * sw * 4;
                        for (int xx = sx0; xx < sx1; xx++)
                        {
                            int s = row + xx * 4;
                            r += src[s];
                            g += src[s + 1];
                            b += src[s + 2];
                            a += src[s + 3];
                            n++;
                        }
                    }

                    int d = (y * dw + x) * 4;
                    dst[d] = (byte)(r / n);
                    dst[d + 1] = (byte)(g / n);
                    dst[d + 2] = (byte)(b / n);
                    dst[d + 3] = (byte)(a / n);
                }
            }
        }
    }
}
