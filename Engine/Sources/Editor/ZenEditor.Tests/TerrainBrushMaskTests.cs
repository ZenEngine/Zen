using Xunit;
using ZenEditor.Core.Assets;
using ZenEditor.Terrain;

namespace ZenEditor.Tests
{
    /// <summary>
    /// 地形ブラシのマスク = テクスチャアセットの画素から作る(<see cref="TerrainBrushMaskImage.FromTexture"/>)。
    /// R チャンネル = 白が効く。一辺は <see cref="TerrainBrushMaskImage.MaxSide"/> まで縮める。ソース画素が無いテクスチャは作らない。
    /// </summary>
    public class TerrainBrushMaskTests
    {
        private static Texture2DAsset Rgba(int width, int height, System.Func<int, int, byte> red)
        {
            var pixels = new byte[width * height * 4];
            for (int y = 0; y < height; y++)
            {
                for (int x = 0; x < width; x++)
                {
                    int i = (y * width + x) * 4;
                    pixels[i] = red(x, y);
                    pixels[i + 1] = 7;
                    pixels[i + 2] = 9;
                    pixels[i + 3] = 255;
                }
            }
            return new Texture2DAsset
            {
                SourceData = new TextureSourceData
                {
                    Width = width,
                    Height = height,
                    Format = ZenEditor.Image.TextureSourceFormat.RGBA8,
                    Pixels = new AssetBulkData(pixels),
                },
            };
        }

        [Fact]
        public void FromTexture_UsesTheRedChannel_RowMajor()
        {
            TerrainBrushMaskImage? mask = TerrainBrushMaskImage.FromTexture(Rgba(4, 2, (x, y) => (byte)(x * 10 + y * 100)), out string status);
            Assert.NotNull(mask);
            Assert.True(mask!.IsValid);
            Assert.Equal((4, 2), (mask.Width, mask.Height));
            Assert.Equal(new byte[] { 0, 10, 20, 30, 100, 110, 120, 130 }, mask.Data);
            Assert.Equal("マスク 4x2", status);
        }

        [Fact]
        public void FromTexture_ShrinksLargeImagesToTheMaxSide()
        {
            TerrainBrushMaskImage? mask = TerrainBrushMaskImage.FromTexture(Rgba(1024, 300, (x, _) => (byte)(x < 512 ? 0 : 255)), out string status);
            Assert.NotNull(mask);
            Assert.Equal((TerrainBrushMaskImage.MaxSide, TerrainBrushMaskImage.MaxSide), (mask!.Width, mask.Height));
            Assert.Equal(0, mask.Data[0]);                               // 左端 = 黒
            Assert.Equal(255, mask.Data[TerrainBrushMaskImage.MaxSide - 1]); // 右端 = 白
            Assert.Contains("→ 256x256", status);
        }

        [Fact]
        public void FromTexture_FloatTexture_UsesTheValueWithoutDisplayGamma()
        {
            // float の 0.5 は 128(表示用の sRGB 変換を通すと 188 になり、マスクが強くなる)。
            var pixels = new byte[2 * 1 * 16];
            System.BitConverter.GetBytes(0.5f).CopyTo(pixels, 0);
            System.BitConverter.GetBytes(2.0f).CopyTo(pixels, 16); // 範囲外は 1 にクランプ
            var texture = new Texture2DAsset
            {
                SourceData = new TextureSourceData
                {
                    Width = 2,
                    Height = 1,
                    Format = ZenEditor.Image.TextureSourceFormat.RGBA32F,
                    Pixels = new AssetBulkData(pixels),
                },
            };
            TerrainBrushMaskImage? mask = TerrainBrushMaskImage.FromTexture(texture, out _);
            Assert.NotNull(mask);
            Assert.Equal(new byte[] { 128, 255 }, mask!.Data);
        }

        [Fact]
        public void FromTexture_WithoutSourcePixels_ReturnsNullWithAReason()
        {
            Assert.Null(TerrainBrushMaskImage.FromTexture(new Texture2DAsset(), out string status));
            Assert.False(string.IsNullOrEmpty(status));
        }
    }
}
