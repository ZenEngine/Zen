using SkiaSharp;
using Xunit;
using ZenEditor.Image;

namespace ZenEditor.Tests
{
    /// <summary>
    /// 手書き baseline JPEG エンコーダの end-to-end 検証。生成 JPEG を実デコーダ(SkiaSharp)で
    /// 読み戻し、寸法とおおよその色が保たれる(=構造だけでなく復号可能)ことを確認する。
    /// </summary>
    public class JpegEncoderTests
    {
        [Fact]
        public void Encode_SolidColor_DecodesToSameSizeAndApproxColor()
        {
            const int w = 40, h = 24;
            byte r = 200, g = 60, b = 40;
            byte[] rgba = new byte[w * h * 4];
            for (int i = 0; i < w * h; i++)
            {
                int s = i * 4;
                rgba[s] = r; rgba[s + 1] = g; rgba[s + 2] = b; rgba[s + 3] = 255;
            }

            byte[] jpeg = JpegEncoder.EncodeRgba(rgba, w, h, quality: 85);

            using SKBitmap decoded = SKBitmap.Decode(jpeg);
            Assert.NotNull(decoded);
            Assert.Equal(w, decoded.Width);
            Assert.Equal(h, decoded.Height);

            SKColor c = decoded.GetPixel(w / 2, h / 2);
            Assert.InRange(c.Red, r - 25, r + 25);
            Assert.InRange(c.Green, g - 25, g + 25);
            Assert.InRange(c.Blue, b - 25, b + 25);
        }

        [Fact]
        public void Encode_Gradient_DecodesAndPreservesLeftRightContrast()
        {
            // 左=暗, 右=明の横グラデ。DCT/量子化/ハフマンが概ね正しければ左右の明暗が保たれる。
            const int w = 64, h = 16;
            byte[] rgba = new byte[w * h * 4];
            for (int y = 0; y < h; y++)
            {
                for (int x = 0; x < w; x++)
                {
                    byte v = (byte)(x * 255 / (w - 1));
                    int s = (y * w + x) * 4;
                    rgba[s] = v; rgba[s + 1] = v; rgba[s + 2] = v; rgba[s + 3] = 255;
                }
            }

            byte[] jpeg = JpegEncoder.EncodeRgba(rgba, w, h, quality: 90);

            using SKBitmap decoded = SKBitmap.Decode(jpeg);
            Assert.Equal(w, decoded.Width);
            Assert.Equal(h, decoded.Height);
            int left = decoded.GetPixel(2, h / 2).Red;
            int right = decoded.GetPixel(w - 3, h / 2).Red;
            Assert.True(left < 60, $"left={left}");
            Assert.True(right > 195, $"right={right}");
        }
    }
}
