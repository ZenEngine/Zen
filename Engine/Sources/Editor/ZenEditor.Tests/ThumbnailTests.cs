using Xunit;
using ZenEditor.Image;

namespace ZenEditor.Tests
{
    /// <summary>サムネイル生成(アスペクト維持ダウンサンプル → baseline JPEG)。</summary>
    public class ThumbnailTests
    {
        [Fact]
        public void FromRgba_AspectFitDownscale_ToJpeg()
        {
            byte[] src = new byte[256 * 128 * 4];
            for (int i = 0; i < src.Length; i++)
            {
                src[i] = (byte)(i * 7);
            }

            byte[] blob = Thumbnail.FromRgba(src, 256, 128, maxSize: 64);

            Assert.True(blob.Length > 2 && blob[0] == 0xFF && blob[1] == 0xD8); // JPEG SOI
            Assert.True(JpegDimensions.TryGet(blob, out int w, out int h));
            Assert.Equal(64, w);          // 長辺 256 → 64
            Assert.Equal(32, h);          // 128 → 32(アスペクト維持)
        }

        [Fact]
        public void FromRgba_DoesNotUpscale()
        {
            byte[] blob = Thumbnail.FromRgba(new byte[8 * 8 * 4], 8, 8, maxSize: 128);

            Assert.True(JpegDimensions.TryGet(blob, out int w, out int h));
            Assert.Equal(8, w);
            Assert.Equal(8, h);
        }

        [Fact]
        public void FromRgba_DefaultMaxSize_LongestSideIs256()
        {
            // 縦長: 長辺(高さ)が 256、短辺は比率維持。既定 maxSize=256。
            byte[] blob = Thumbnail.FromRgba(new byte[128 * 512 * 4], 128, 512);

            Assert.True(JpegDimensions.TryGet(blob, out int w, out int h));
            Assert.Equal(256, h);
            Assert.Equal(64, w);
        }
    }
}
