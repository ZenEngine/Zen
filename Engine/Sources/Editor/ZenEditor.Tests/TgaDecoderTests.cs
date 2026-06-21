using System.Collections.Generic;
using Xunit;
using ZenEditor.Image;

namespace ZenEditor.Tests
{
    /// <summary>TGA デコーダ: 無圧縮/RLE、BGR→RGBA、上下原点反転を検証。</summary>
    public class TgaDecoderTests
    {
        private static byte[] Header(int width, int height, byte imageType, byte depth, byte descriptor)
        {
            var h = new byte[18];
            h[2] = imageType;
            h[12] = (byte)(width & 0xFF);
            h[13] = (byte)(width >> 8);
            h[14] = (byte)(height & 0xFF);
            h[15] = (byte)(height >> 8);
            h[16] = depth;
            h[17] = descriptor;
            return h;
        }

        private static (byte r, byte g, byte b, byte a) Px(DecodedImage img, int x, int y)
        {
            int i = (y * img.Width + x) * 4;
            return (img.Pixels[i], img.Pixels[i + 1], img.Pixels[i + 2], img.Pixels[i + 3]);
        }

        [Fact]
        public void Decode_Uncompressed32_BottomOrigin_FlipsAndSwapsBgra()
        {
            // 2x2・32bit・無圧縮・下原点(descriptor=0)。格納は下行から、画素は BGRA。
            var bytes = new List<byte>(Header(2, 2, imageType: 2, depth: 32, descriptor: 0));
            // file row0 = 画像の下行: Blue, White
            bytes.AddRange(new byte[] { 255, 0, 0, 255 });     // Blue  (B,G,R,A)
            bytes.AddRange(new byte[] { 255, 255, 255, 255 }); // White
            // file row1 = 画像の上行: Red, Green
            bytes.AddRange(new byte[] { 0, 0, 255, 255 });     // Red
            bytes.AddRange(new byte[] { 0, 255, 0, 255 });     // Green

            Assert.True(TgaDecoder.TryDecode(bytes.ToArray(), out DecodedImage? img));
            Assert.NotNull(img);
            Assert.Equal(2, img!.Width);
            Assert.Equal(2, img.Height);

            // 下原点なので反転され、左上が Red になる。
            Assert.Equal(((byte)255, (byte)0, (byte)0, (byte)255), Px(img, 0, 0));   // Red
            Assert.Equal(((byte)0, (byte)255, (byte)0, (byte)255), Px(img, 1, 0));   // Green
            Assert.Equal(((byte)0, (byte)0, (byte)255, (byte)255), Px(img, 0, 1));   // Blue
            Assert.Equal(((byte)255, (byte)255, (byte)255, (byte)255), Px(img, 1, 1)); // White
        }

        [Fact]
        public void Decode_Rle24_TopOrigin_ExpandsRun()
        {
            // 2x1・24bit・RLE・上原点(descriptor=0x20)。1 つの RLE パケットで同色 2 画素。
            var bytes = new List<byte>(Header(2, 1, imageType: 10, depth: 24, descriptor: 0x20));
            bytes.Add(0x81);                       // RLE packet, count = (1)+1 = 2
            bytes.AddRange(new byte[] { 10, 20, 30 }); // BGR -> RGBA(30,20,10,255)

            Assert.True(TgaDecoder.TryDecode(bytes.ToArray(), out DecodedImage? img));
            Assert.NotNull(img);
            Assert.Equal(((byte)30, (byte)20, (byte)10, (byte)255), Px(img!, 0, 0));
            Assert.Equal(((byte)30, (byte)20, (byte)10, (byte)255), Px(img, 1, 0));
        }

        [Fact]
        public void TryReadInfo_ReadsDimensionsWithoutFullDecode()
        {
            byte[] header = Header(640, 480, imageType: 2, depth: 32, descriptor: 0);
            Assert.True(TgaDecoder.TryReadInfo(header, out ImageInfo info));
            Assert.Equal(640, info.Width);
            Assert.Equal(480, info.Height);
            Assert.True(info.HasAlpha);
        }

        [Fact]
        public void TryDecode_RejectsTruncated()
        {
            Assert.False(TgaDecoder.TryDecode(new byte[] { 1, 2, 3 }, out _));
        }
    }
}
