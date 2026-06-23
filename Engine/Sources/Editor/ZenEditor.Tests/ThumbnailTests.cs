using Xunit;
using ZenEditor.Image;

namespace ZenEditor.Tests
{
    /// <summary>サムネイル生成(アスペクト維持の面積平均ダウンサンプル)+ blob 往復。</summary>
    public class ThumbnailTests
    {
        [Fact]
        public void FromRgba_AspectFitDownscale()
        {
            byte[] src = new byte[256 * 128 * 4];
            for (int i = 0; i < src.Length; i++)
            {
                src[i] = (byte)(i * 7);
            }

            byte[] blob = Thumbnail.FromRgba(src, 256, 128, maxSize: 64);

            Assert.True(Thumbnail.TryUnpack(blob, out int w, out int h, out var rgba));
            Assert.Equal(64, w);          // 256 → 64 (scale 0.25)
            Assert.Equal(32, h);          // 128 → 32
            Assert.Equal(w * h * 4, rgba.Length);
        }

        [Fact]
        public void FromRgba_DoesNotUpscale()
        {
            byte[] blob = Thumbnail.FromRgba(new byte[8 * 8 * 4], 8, 8, maxSize: 128);

            Assert.True(Thumbnail.TryUnpack(blob, out int w, out int h, out _));
            Assert.Equal(8, w);
            Assert.Equal(8, h);
        }
    }
}
