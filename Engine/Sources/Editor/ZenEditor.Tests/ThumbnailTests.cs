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
        public void CompositeOverCheckerboard_TransparentBecomesChecker_OpaqueUnchanged()
        {
            const int size = 64; // セル = max(4, 64/16) = 4px
            byte[] rgba = new byte[size * size * 4];
            // 左半分 = 不透明の赤、右半分 = 完全透明。
            for (int y = 0; y < size; y++)
            {
                for (int x = 0; x < size / 2; x++)
                {
                    int i = (y * size + x) * 4;
                    rgba[i] = 200;
                    rgba[i + 3] = 255;
                }
            }

            Thumbnail.CompositeOverCheckerboard(rgba, size, size);

            Assert.Equal(200, rgba[0]);   // 不透明側は不変
            Assert.Equal(255, rgba[3]);

            int right = (0 * size + size - 1) * 4; // 透明側はチェッカー色(グレー)で全不透明
            Assert.Equal(rgba[right], rgba[right + 1]);
            Assert.Equal(rgba[right], rgba[right + 2]);
            Assert.True(rgba[right] > 0);
            Assert.Equal(255, rgba[right + 3]);

            // 隣接セル同士で明暗が異なる(セル幅 4px)。
            int cellA = (0 * size + size / 2) * 4;
            int cellB = (0 * size + size / 2 + 4) * 4;
            Assert.NotEqual(rgba[cellA], rgba[cellB]);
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
