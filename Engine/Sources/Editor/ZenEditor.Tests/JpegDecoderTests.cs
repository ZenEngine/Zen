using System;
using Xunit;
using ZenEditor.Image;

namespace ZenEditor.Tests
{
    /// <summary>JPEG デコーダ: エンコーダとの往復・寸法読み・グレースケール・不正入力を検証。</summary>
    public class JpegDecoderTests
    {
        /// <summary>滑らかなグラデーション画像(JPEG は高周波に弱いので往復比較はこれで行う)。</summary>
        private static byte[] MakeGradient(int width, int height)
        {
            var rgba = new byte[width * height * 4];
            for (int y = 0; y < height; y++)
            {
                for (int x = 0; x < width; x++)
                {
                    int i = ((y * width) + x) * 4;
                    rgba[i + 0] = (byte)(x * 255 / Math.Max(1, width - 1));
                    rgba[i + 1] = (byte)(y * 255 / Math.Max(1, height - 1));
                    rgba[i + 2] = 64;
                    rgba[i + 3] = 255;
                }
            }
            return rgba;
        }

        private static void AssertClose(byte expected, byte actual, int tolerance, string what)
        {
            Assert.True(Math.Abs(expected - actual) <= tolerance,
                $"{what}: expected {expected} ± {tolerance}, got {actual}");
        }

        [Fact]
        public void Decode_RoundTripsEncoder_WithinQuantizationError()
        {
            const int width = 37; // MCU 境界に揃わない寸法(端ブロックの切り出しを効かせる)。
            const int height = 19;
            byte[] source = MakeGradient(width, height);
            byte[] jpeg = JpegEncoder.EncodeRgba(source, width, height, quality: 95);

            Assert.True(JpegDecoder.TryDecode(jpeg, out DecodedImage? image));
            Assert.NotNull(image);
            Assert.Equal(width, image!.Width);
            Assert.Equal(height, image.Height);
            Assert.Equal(width * height * 4, image.Pixels.Length);

            for (int y = 0; y < height; y++)
            {
                for (int x = 0; x < width; x++)
                {
                    int i = ((y * width) + x) * 4;
                    AssertClose(source[i + 0], image.Pixels[i + 0], 12, $"R({x},{y})");
                    AssertClose(source[i + 1], image.Pixels[i + 1], 12, $"G({x},{y})");
                    AssertClose(source[i + 2], image.Pixels[i + 2], 12, $"B({x},{y})");
                    Assert.Equal(255, image.Pixels[i + 3]); // JPEG は不透明。
                }
            }
        }

        [Fact]
        public void Decode_FlatColor_KeepsColorAndOrigin()
        {
            // 左半分だけ赤の 16x16。左上原点で保存されることを確認する。
            const int size = 16;
            var source = new byte[size * size * 4];
            for (int y = 0; y < size; y++)
            {
                for (int x = 0; x < size; x++)
                {
                    int i = ((y * size) + x) * 4;
                    source[i + 0] = (byte)(x < size / 2 ? 200 : 20);
                    source[i + 1] = 20;
                    source[i + 2] = 20;
                    source[i + 3] = 255;
                }
            }
            byte[] jpeg = JpegEncoder.EncodeRgba(source, size, size, quality: 95);
            Assert.True(JpegDecoder.TryDecode(jpeg, out DecodedImage? image));

            int left = ((4 * size) + 2) * 4;
            int right = ((4 * size) + size - 3) * 4;
            AssertClose(200, image!.Pixels[left], 15, "left R");
            AssertClose(20, image.Pixels[right], 15, "right R");
        }

        [Fact]
        public void TryReadInfo_ReadsDimensionsWithoutDecoding()
        {
            byte[] jpeg = JpegEncoder.EncodeRgba(MakeGradient(64, 48), 64, 48, quality: 80);
            Assert.True(JpegDecoder.TryReadInfo(jpeg, out ImageInfo info));
            Assert.Equal(64, info.Width);
            Assert.Equal(48, info.Height);
            Assert.False(info.HasAlpha);
        }

        [Fact]
        public void Decode_Grayscale_ExpandsToRgb()
        {
            // 1 成分 baseline を手組みする(SOI/DQT(全 1)/SOF0/DHT/SOS/EOI)。
            // DC 差分 0・EOB のみ = 全係数 0 → サンプル 128 の一様グレー。
            var bytes = new System.Collections.Generic.List<byte>();
            void Marker(byte m) { bytes.Add(0xFF); bytes.Add(m); }
            void Segment(byte m, byte[] payload)
            {
                Marker(m);
                int length = payload.Length + 2;
                bytes.Add((byte)(length >> 8));
                bytes.Add((byte)(length & 0xFF));
                bytes.AddRange(payload);
            }

            Marker(0xD8);
            var quant = new byte[65];
            for (int i = 1; i <= 64; i++)
            {
                quant[i] = 1;
            }
            Segment(0xDB, quant);
            Segment(0xC0, new byte[] { 8, 0, 8, 0, 8, 1, 1, 0x11, 0 }); // 8x8・1 成分・1x1 サンプリング

            // DC 表: 長さ 2 の符号語 1 個(値 0)。AC 表: 長さ 2 の符号語 1 個(値 0 = EOB)。
            Segment(0xC4, new byte[] { 0x00, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x00 });
            Segment(0xC4, new byte[] { 0x10, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x00 });
            Segment(0xDA, new byte[] { 1, 1, 0x00, 0, 63, 0 });
            bytes.Add(0x0F); // DC=00(size 0)+ AC=00(EOB)+ 1 詰め。
            Marker(0xD9);

            Assert.True(JpegDecoder.TryDecode(bytes.ToArray(), out DecodedImage? image));
            Assert.Equal(8, image!.Width);
            Assert.Equal(8, image.Height);
            for (int i = 0; i < 8 * 8; i++)
            {
                AssertClose(128, image.Pixels[i * 4], 1, "gray R");
                Assert.Equal(image.Pixels[i * 4], image.Pixels[(i * 4) + 1]);
                Assert.Equal(image.Pixels[i * 4], image.Pixels[(i * 4) + 2]);
                Assert.Equal(255, image.Pixels[(i * 4) + 3]);
            }
        }

        [Fact]
        public void Decode_RejectsGarbage()
        {
            Assert.False(JpegDecoder.TryDecode(new byte[] { 1, 2, 3 }, out _));
            Assert.False(JpegDecoder.TryDecode(new byte[] { 0xFF, 0xD8, 0xFF, 0xD9 }, out _)); // フレーム無し
            Assert.False(JpegDecoder.TryReadInfo(new byte[] { 0xFF, 0xD8, 0xFF, 0xD9 }, out _));
        }
    }
}
