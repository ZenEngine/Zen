using System;
using System.Collections.Generic;
using System.IO;
using System.IO.Compression;
using Xunit;
using ZenEditor.Core.Assets;
using ZenEditor.Image;

namespace ZenEditor.Tests
{
    /// <summary>
    /// PNG の 1/2/4bit 深度(gray・palette)。1bit のマスクやメタリック(全面 0 / 全面 1)を書き出すツールがあり、
    /// 以前は取り込みで黙って失敗していた(Sponza の Dielectric_metallic.png など。2026-10-04)。
    /// </summary>
    public sealed class PngDecoderSubByteTests
    {
        [Fact]
        public void Gray1_UnpacksBitsMsbFirst_AndIgnoresRowPadding()
        {
            // 幅 10 = 2 バイト/行(下位 6 ビットは詰め物)。1 行目 = 1010101010、2 行目 = 全部 1。
            byte[] png = MakePng(10, 2, bitDepth: 1, colorType: 0,
                rows: new[] { new byte[] { 0b1010_1010, 0b1011_1111 }, new byte[] { 0xFF, 0xFF } });

            Assert.True(PngDecoder.TryDecode(png, out DecodedImage? image));
            Assert.Equal(TextureSourceFormat.G8, image!.Format);
            Assert.Equal(new byte[] { 255, 0, 255, 0, 255, 0, 255, 0, 255, 0 }, image.Pixels[..10]);
            Assert.All(image.Pixels[10..], value => Assert.Equal(255, value));
        }

        [Theory]
        [InlineData(2, new byte[] { 0b00_01_10_11 }, new byte[] { 0, 85, 170, 255 })]
        [InlineData(4, new byte[] { 0x0F, 0x80 }, new byte[] { 0, 255, 136, 0 })]
        public void Gray2And4_ScaleToTheFullByteRange(int bitDepth, byte[] row, byte[] expected)
        {
            byte[] png = MakePng(4, 1, bitDepth, colorType: 0, rows: new[] { row });

            Assert.True(PngDecoder.TryDecode(png, out DecodedImage? image));
            Assert.Equal(expected, image!.Pixels);
        }

        [Fact]
        public void Palette2_UsesTheIndexAndTransparency()
        {
            byte[] palette = { 10, 20, 30, 40, 50, 60, 70, 80, 90 };
            byte[] alpha = { 0, 128 }; // 3 番目の色は tRNS に無い = 不透明
            byte[] png = MakePng(3, 1, bitDepth: 2, colorType: 3, rows: new[] { new byte[] { 0b10_01_00_00 } }, palette, alpha);

            Assert.True(PngDecoder.TryDecode(png, out DecodedImage? image));
            Assert.Equal(TextureSourceFormat.RGBA8, image!.Format);
            Assert.Equal(new byte[] { 70, 80, 90, 255, 40, 50, 60, 128, 10, 20, 30, 0 }, image.Pixels);
        }

        [Fact]
        public void SubFilter_OnSubByteDepth_UsesTheByteToTheLeft()
        {
            // フィルタ 1(Sub)。1bit では「左の画素」の距離は 1 バイト(PNG 仕様)。0x0F, 0xF0 を差分で符号化する。
            byte[] png = MakePng(16, 1, bitDepth: 1, colorType: 0,
                rows: new[] { new byte[] { 0x0F, unchecked((byte)(0xF0 - 0x0F)) } }, filter: 1);

            Assert.True(PngDecoder.TryDecode(png, out DecodedImage? image));
            Assert.Equal(new byte[] { 0, 0, 0, 0, 255, 255, 255, 255, 255, 255, 255, 255, 0, 0, 0, 0 }, image!.Pixels);
        }

        [Theory]
        [InlineData(1, 2)] // RGB は 8/16bit だけ
        [InlineData(4, 4)] // gray+alpha も
        [InlineData(16, 3)] // palette は 16bit が無い
        public void DepthsTheSpecDoesNotAllow_AreRejected(int bitDepth, int colorType)
        {
            byte[] png = MakePng(1, 1, bitDepth, colorType, rows: new[] { new byte[8] }, palette: new byte[3]);

            Assert.False(PngDecoder.TryDecode(png, out _));
        }

        [Fact]
        public void HugeSubByteImage_WhoseExpandedSizeOverflowsInt_IsRejectedWithoutThrowing()
        {
            // 1bit パレット 23171×23171: 行データ(約 6700 万バイト・ゼロ)は int に収まり全部解凍できるが、RGBA8 へ展開すると
            // 23171²×4 が int で巡回していた(OverflowException が TryDecode の外へ出た)。解凍前に false で弾く。
            const int size = 23171;
            int stride = (size + 7) / 8;
            using var deflated = new MemoryStream();
            using (var zlib = new ZLibStream(deflated, CompressionLevel.Fastest, leaveOpen: true))
            {
                byte[] row = new byte[stride + 1]; // フィルタ 0 + 全画素 index 0
                for (int y = 0; y < size; y++)
                {
                    zlib.Write(row, 0, row.Length);
                }
            }
            var png = new List<byte> { 0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A };
            var ihdr = new List<byte>();
            ihdr.AddRange(BigEndian(size));
            ihdr.AddRange(BigEndian(size));
            ihdr.AddRange(new byte[] { 1, 3, 0, 0, 0 });
            png.AddRange(Chunk("IHDR", ihdr.ToArray()));
            png.AddRange(Chunk("PLTE", new byte[6]));
            png.AddRange(Chunk("IDAT", deflated.ToArray()));
            png.AddRange(Chunk("IEND", Array.Empty<byte>()));

            Assert.False(PngDecoder.TryDecode(png.ToArray(), out _));
        }

        // ---- ヘルパ: 行のバイト列をそのまま詰める(フィルタ種別は全行共通)。CRC は検証されないのでゼロ。 ----

        private static byte[] MakePng(int width, int height, int bitDepth, int colorType, byte[][] rows,
            byte[]? palette = null, byte[]? alpha = null, byte filter = 0)
        {
            var raw = new List<byte>();
            foreach (byte[] row in rows)
            {
                raw.Add(filter);
                raw.AddRange(row);
            }
            using var deflated = new MemoryStream();
            using (var zlib = new ZLibStream(deflated, CompressionLevel.Fastest, leaveOpen: true))
            {
                zlib.Write(raw.ToArray(), 0, raw.Count);
            }

            var png = new List<byte> { 0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A };
            var ihdr = new List<byte>();
            ihdr.AddRange(BigEndian(width));
            ihdr.AddRange(BigEndian(height));
            ihdr.Add((byte)bitDepth);
            ihdr.Add((byte)colorType);
            ihdr.AddRange(new byte[] { 0, 0, 0 });
            png.AddRange(Chunk("IHDR", ihdr.ToArray()));
            if (palette != null)
            {
                png.AddRange(Chunk("PLTE", palette));
            }
            if (alpha != null)
            {
                png.AddRange(Chunk("tRNS", alpha));
            }
            png.AddRange(Chunk("IDAT", deflated.ToArray()));
            png.AddRange(Chunk("IEND", Array.Empty<byte>()));
            return png.ToArray();
        }

        private static byte[] Chunk(string type, byte[] data)
        {
            var chunk = new List<byte>();
            chunk.AddRange(BigEndian(data.Length));
            foreach (char c in type)
            {
                chunk.Add((byte)c);
            }
            chunk.AddRange(data);
            chunk.AddRange(new byte[4]);
            return chunk.ToArray();
        }

        private static byte[] BigEndian(int value) =>
            new[] { (byte)(value >> 24), (byte)(value >> 16), (byte)(value >> 8), (byte)value };
    }
}
