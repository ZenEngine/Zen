using System;
using System.Buffers.Binary;

namespace ZenEditor.Image
{
    /// <summary>
    /// アセットのサムネイル(自己記述 blob: <c>[w:i32][h:i32][rgba8...]</c>)。
    /// RGBA8 ソースをアスペクト維持で縮小(面積平均=area average。拡大はしない)して生成する。
    /// .znasset の Thumbnail セクションへそのまま格納し、コンテンツブラウザが読む。reflection ゼロ。
    /// </summary>
    public static class Thumbnail
    {
        public const int DefaultMaxSize = 128;
        private const int HeaderSize = 8;

        /// <summary>RGBA8 ソースから縮小サムネイル blob を作る。</summary>
        public static byte[] FromRgba(byte[] sourceRgba, int sourceWidth, int sourceHeight, int maxSize = DefaultMaxSize)
        {
            Resize(sourceRgba, sourceWidth, sourceHeight, maxSize, out int dw, out int dh, out byte[] pixels);
            byte[] blob = new byte[HeaderSize + pixels.Length];
            BinaryPrimitives.WriteInt32LittleEndian(blob.AsSpan(0), dw);
            BinaryPrimitives.WriteInt32LittleEndian(blob.AsSpan(4), dh);
            pixels.CopyTo(blob.AsSpan(HeaderSize));
            return blob;
        }

        public static bool TryUnpack(ReadOnlySpan<byte> blob, out int width, out int height, out ReadOnlySpan<byte> rgba)
        {
            width = 0;
            height = 0;
            rgba = default;
            if (blob.Length < HeaderSize)
            {
                return false;
            }
            width = BinaryPrimitives.ReadInt32LittleEndian(blob.Slice(0, 4));
            height = BinaryPrimitives.ReadInt32LittleEndian(blob.Slice(4, 4));
            if (width <= 0 || height <= 0 || blob.Length < HeaderSize + width * height * 4)
            {
                return false;
            }
            rgba = blob.Slice(HeaderSize, width * height * 4);
            return true;
        }

        // アスペクト維持で maxSize に収める面積平均ダウンサンプル(拡大はしない)。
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
