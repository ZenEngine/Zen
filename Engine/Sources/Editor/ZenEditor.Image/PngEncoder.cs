using System;
using System.Buffers.Binary;
using System.IO;

namespace ZenEditor.Image
{
    /// <summary>
    /// 最小 PNG エンコーダ(8bit RGBA・非圧縮 deflate = stored ブロック)。ヒートマップ/バジェット地図の書き出しのように
    /// 「他ツールで開ける」ことだけが要件の画像用。圧縮は行わない(依存ゼロ・決定的な出力)。
    /// </summary>
    public static class PngEncoder
    {
        private static readonly uint[] CrcTable = BuildCrcTable();

        /// <summary>RGBA8(行優先・上から)を PNG バイト列へ。</summary>
        public static byte[] EncodeRgba(ReadOnlySpan<byte> rgba, int width, int height)
        {
            if (width <= 0 || height <= 0) throw new ArgumentOutOfRangeException(nameof(width));
            if (rgba.Length < width * height * 4) throw new ArgumentException("pixel buffer too small", nameof(rgba));

            // フィルタ 0 の生スキャンライン(先頭 1 バイト = フィルタ種)。
            int stride = width * 4;
            var raw = new byte[(stride + 1) * height];
            for (int y = 0; y < height; y++)
            {
                raw[y * (stride + 1)] = 0;
                rgba.Slice(y * stride, stride).CopyTo(raw.AsSpan(y * (stride + 1) + 1, stride));
            }
            byte[] zlib = ZlibStored(raw);

            using var stream = new MemoryStream();
            stream.Write(new byte[] { 0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A });
            var ihdr = new byte[13];
            BinaryPrimitives.WriteInt32BigEndian(ihdr.AsSpan(0, 4), width);
            BinaryPrimitives.WriteInt32BigEndian(ihdr.AsSpan(4, 4), height);
            ihdr[8] = 8;  // bit depth
            ihdr[9] = 6;  // colour type RGBA
            ihdr[10] = 0; // compression
            ihdr[11] = 0; // filter
            ihdr[12] = 0; // interlace
            WriteChunk(stream, "IHDR", ihdr);
            WriteChunk(stream, "IDAT", zlib);
            WriteChunk(stream, "IEND", Array.Empty<byte>());
            return stream.ToArray();
        }

        /// <summary>zlib コンテナ(CMF/FLG)+ stored deflate ブロック(≤ 65535 バイト単位)+ Adler-32。</summary>
        private static byte[] ZlibStored(byte[] data)
        {
            int blocks = Math.Max(1, (data.Length + 65534) / 65535);
            var output = new byte[2 + data.Length + blocks * 5 + 4];
            int o = 0;
            output[o++] = 0x78; // CM = 8, CINFO = 7
            output[o++] = 0x01; // FCHECK(0x7801 % 31 == 0), no dict, fastest
            int offset = 0;
            for (int b = 0; b < blocks; b++)
            {
                int len = Math.Min(65535, data.Length - offset);
                output[o++] = (byte)(b == blocks - 1 ? 1 : 0); // BFINAL, BTYPE = 00
                output[o++] = (byte)(len & 0xFF);
                output[o++] = (byte)(len >> 8);
                output[o++] = (byte)(~len & 0xFF);
                output[o++] = (byte)((~len >> 8) & 0xFF);
                Array.Copy(data, offset, output, o, len);
                o += len;
                offset += len;
            }
            uint a = 1, bsum = 0;
            foreach (byte v in data)
            {
                a = (a + v) % 65521;
                bsum = (bsum + a) % 65521;
            }
            BinaryPrimitives.WriteUInt32BigEndian(output.AsSpan(o, 4), (bsum << 16) | a);
            o += 4;
            Array.Resize(ref output, o);
            return output;
        }

        private static void WriteChunk(Stream stream, string type, byte[] data)
        {
            Span<byte> len = stackalloc byte[4];
            BinaryPrimitives.WriteInt32BigEndian(len, data.Length);
            stream.Write(len);
            var typeBytes = new byte[4];
            for (int i = 0; i < 4; i++) typeBytes[i] = (byte)type[i];
            stream.Write(typeBytes);
            stream.Write(data);
            uint crc = Crc32(typeBytes, 0xFFFFFFFFu);
            crc = Crc32(data, crc);
            Span<byte> crcBytes = stackalloc byte[4];
            BinaryPrimitives.WriteUInt32BigEndian(crcBytes, crc ^ 0xFFFFFFFFu);
            stream.Write(crcBytes);
        }

        private static uint Crc32(ReadOnlySpan<byte> data, uint crc)
        {
            foreach (byte b in data)
            {
                crc = CrcTable[(crc ^ b) & 0xFF] ^ (crc >> 8);
            }
            return crc;
        }

        private static uint[] BuildCrcTable()
        {
            var table = new uint[256];
            for (uint n = 0; n < 256; n++)
            {
                uint c = n;
                for (int k = 0; k < 8; k++)
                {
                    c = (c & 1) != 0 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
                }
                table[n] = c;
            }
            return table;
        }
    }
}
