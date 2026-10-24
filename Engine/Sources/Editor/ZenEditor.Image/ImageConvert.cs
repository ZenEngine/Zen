using System;

namespace ZenEditor.Image
{
    /// <summary>
    /// ソースピクセル形式どうしの変換。<b>エディタ側の表示・判定用</b>(サムネイル、法線らしさの推定)で、
    /// cook が焼く実データは native 側が元形式のまま読む。ここで潰した結果は保存しない。
    /// </summary>
    public static class ImageConvert
    {
        /// <summary>
        /// 任意のソース形式を RGBA8 へ変換する。既に RGBA8 なら同じ配列を返す(コピーしない)。
        /// 16bit は上位バイト、float はリニア → クランプ → sRGB エンコード(表示用の見え方に合わせる)。
        /// </summary>
        public static byte[] ToRgba8(byte[] pixels, int width, int height, TextureSourceFormat format)
        {
            if (format == TextureSourceFormat.RGBA8)
            {
                return pixels;
            }

            int count = width * height;
            int bpp = TextureSourceFormatInfo.BytesPerPixel(format);
            if (count <= 0 || pixels.Length < (long)count * bpp)
            {
                return Array.Empty<byte>();
            }

            byte[] rgba = new byte[count * 4];
            for (int i = 0; i < count; i++)
            {
                int src = i * bpp;
                int dst = i * 4;
                switch (format)
                {
                    case TextureSourceFormat.G8:
                    {
                        byte g = pixels[src];
                        rgba[dst] = g; rgba[dst + 1] = g; rgba[dst + 2] = g; rgba[dst + 3] = 255;
                        break;
                    }
                    case TextureSourceFormat.G16:
                    {
                        byte g = pixels[src + 1]; // 上位バイト(リトルエンディアン)
                        rgba[dst] = g; rgba[dst + 1] = g; rgba[dst + 2] = g; rgba[dst + 3] = 255;
                        break;
                    }
                    case TextureSourceFormat.RGBA16:
                        rgba[dst] = pixels[src + 1];
                        rgba[dst + 1] = pixels[src + 3];
                        rgba[dst + 2] = pixels[src + 5];
                        rgba[dst + 3] = pixels[src + 7];
                        break;
                    case TextureSourceFormat.RGBA16F:
                        for (int c = 0; c < 4; c++)
                        {
                            float v = (float)BitConverter.UInt16BitsToHalf(
                                (ushort)(pixels[src + c * 2] | (pixels[src + c * 2 + 1] << 8)));
                            rgba[dst + c] = c == 3 ? UnormToByte(v) : LinearToSrgbByte(v);
                        }
                        break;
                    case TextureSourceFormat.RGBA32F:
                        for (int c = 0; c < 4; c++)
                        {
                            float v = BitConverter.ToSingle(pixels, src + c * 4);
                            rgba[dst + c] = c == 3 ? UnormToByte(v) : LinearToSrgbByte(v);
                        }
                        break;
                    default:
                        return pixels;
                }
            }
            return rgba;
        }

        /// <summary>
        /// R チャンネルを値のまま u8(0..255)で取り出す(マスク・重みの読み取り用。表示用の sRGB 変換はしない)。
        /// 8bit はそのまま、16bit は上位バイト、float は [0,1] にクランプして丸める。グレースケールは灰色の値。
        /// </summary>
        public static byte[] RedToUnorm8(byte[] pixels, int width, int height, TextureSourceFormat format)
        {
            int count = width * height;
            int bpp = TextureSourceFormatInfo.BytesPerPixel(format);
            if (count <= 0 || pixels.Length < (long)count * bpp)
            {
                return Array.Empty<byte>();
            }
            byte[] red = new byte[count];
            for (int i = 0; i < count; i++)
            {
                int src = i * bpp;
                red[i] = format switch
                {
                    TextureSourceFormat.RGBA8 or TextureSourceFormat.G8 => pixels[src],
                    TextureSourceFormat.G16 or TextureSourceFormat.RGBA16 => pixels[src + 1], // 上位バイト(リトルエンディアン)
                    TextureSourceFormat.RGBA16F => UnormToByte((float)BitConverter.UInt16BitsToHalf((ushort)(pixels[src] | (pixels[src + 1] << 8)))),
                    TextureSourceFormat.RGBA32F => UnormToByte(BitConverter.ToSingle(pixels, src)),
                    _ => pixels[src],
                };
            }
            return red;
        }

        private static byte UnormToByte(float v)
            => (byte)Math.Clamp((int)MathF.Round(v * 255.0f), 0, 255);

        /// <summary>リニア → sRGB(IEC 61966-2-1)。範囲外はクランプ。</summary>
        private static byte LinearToSrgbByte(float linear)
        {
            float v = Math.Clamp(linear, 0.0f, 1.0f);
            float srgb = v <= 0.0031308f ? v * 12.92f : (1.055f * MathF.Pow(v, 1.0f / 2.4f)) - 0.055f;
            return UnormToByte(srgb);
        }
    }
}
