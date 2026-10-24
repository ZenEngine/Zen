using System;
using System.Collections.Generic;

namespace ZenEditor.Image
{
    /// <summary>
    /// 依存ゼロ・AOT 安全な baseline JPEG エンコーダ(逐次 DCT・4:4:4・標準ハフマン表)。
    /// RGBA8(左上原点)→ JPEG バイト列。サムネイル用途(小画像)なので直接 DCT で十分。
    /// デコードは <see cref="JpegDecoder"/> 側(表示だけなら Avalonia/Skia でも読める)。
    /// </summary>
    public static class JpegEncoder
    {
        // ===== 標準量子化表(Annex K, 自然順=行優先)=====
        private static readonly int[] LumaQuant =
        {
            16,11,10,16,24,40,51,61,
            12,12,14,19,26,58,60,55,
            14,13,16,24,40,57,69,56,
            14,17,22,29,51,87,80,62,
            18,22,37,56,68,109,103,77,
            24,35,55,64,81,104,113,92,
            49,64,78,87,103,121,120,101,
            72,92,95,98,112,100,103,99,
        };

        private static readonly int[] ChromaQuant =
        {
            17,18,24,47,99,99,99,99,
            18,21,26,66,99,99,99,99,
            24,26,56,99,99,99,99,99,
            47,66,99,99,99,99,99,99,
            99,99,99,99,99,99,99,99,
            99,99,99,99,99,99,99,99,
            99,99,99,99,99,99,99,99,
            99,99,99,99,99,99,99,99,
        };

        // ジグザグ順(シーケンス位置 → 自然順インデックス)。
        private static readonly int[] ZigZag =
        {
            0, 1, 8,16, 9, 2, 3,10,
            17,24,32,25,18,11, 4, 5,
            12,19,26,33,40,48,41,34,
            27,20,13, 6, 7,14,21,28,
            35,42,49,56,57,50,43,36,
            29,22,15,23,30,37,44,51,
            58,59,52,45,38,31,39,46,
            53,60,61,54,47,55,62,63,
        };

        // ===== 標準ハフマン表(Annex K)=====
        private static readonly byte[] DcLumaBits = { 0,1,5,1,1,1,1,1,1,0,0,0,0,0,0,0 };
        private static readonly byte[] DcLumaVals = { 0,1,2,3,4,5,6,7,8,9,10,11 };
        private static readonly byte[] DcChromaBits = { 0,3,1,1,1,1,1,1,1,1,1,0,0,0,0,0 };
        private static readonly byte[] DcChromaVals = { 0,1,2,3,4,5,6,7,8,9,10,11 };

        private static readonly byte[] AcLumaBits = { 0,2,1,3,3,2,4,3,5,5,4,4,0,0,1,0x7d };
        private static readonly byte[] AcLumaVals =
        {
            0x01,0x02,0x03,0x00,0x04,0x11,0x05,0x12,0x21,0x31,0x41,0x06,0x13,0x51,0x61,0x07,
            0x22,0x71,0x14,0x32,0x81,0x91,0xA1,0x08,0x23,0x42,0xB1,0xC1,0x15,0x52,0xD1,0xF0,
            0x24,0x33,0x62,0x72,0x82,0x09,0x0A,0x16,0x17,0x18,0x19,0x1A,0x25,0x26,0x27,0x28,
            0x29,0x2A,0x34,0x35,0x36,0x37,0x38,0x39,0x3A,0x43,0x44,0x45,0x46,0x47,0x48,0x49,
            0x4A,0x53,0x54,0x55,0x56,0x57,0x58,0x59,0x5A,0x63,0x64,0x65,0x66,0x67,0x68,0x69,
            0x6A,0x73,0x74,0x75,0x76,0x77,0x78,0x79,0x7A,0x83,0x84,0x85,0x86,0x87,0x88,0x89,
            0x8A,0x92,0x93,0x94,0x95,0x96,0x97,0x98,0x99,0x9A,0xA2,0xA3,0xA4,0xA5,0xA6,0xA7,
            0xA8,0xA9,0xAA,0xB2,0xB3,0xB4,0xB5,0xB6,0xB7,0xB8,0xB9,0xBA,0xC2,0xC3,0xC4,0xC5,
            0xC6,0xC7,0xC8,0xC9,0xCA,0xD2,0xD3,0xD4,0xD5,0xD6,0xD7,0xD8,0xD9,0xDA,0xE1,0xE2,
            0xE3,0xE4,0xE5,0xE6,0xE7,0xE8,0xE9,0xEA,0xF1,0xF2,0xF3,0xF4,0xF5,0xF6,0xF7,0xF8,
            0xF9,0xFA,
        };

        private static readonly byte[] AcChromaBits = { 0,2,1,2,4,4,3,4,7,5,4,4,0,1,2,0x77 };
        private static readonly byte[] AcChromaVals =
        {
            0x00,0x01,0x02,0x03,0x11,0x04,0x05,0x21,0x31,0x06,0x12,0x41,0x51,0x07,0x61,0x71,
            0x13,0x22,0x32,0x81,0x08,0x14,0x42,0x91,0xA1,0xB1,0xC1,0x09,0x23,0x33,0x52,0xF0,
            0x15,0x62,0x72,0xD1,0x0A,0x16,0x24,0x34,0xE1,0x25,0xF1,0x17,0x18,0x19,0x1A,0x26,
            0x27,0x28,0x29,0x2A,0x35,0x36,0x37,0x38,0x39,0x3A,0x43,0x44,0x45,0x46,0x47,0x48,
            0x49,0x4A,0x53,0x54,0x55,0x56,0x57,0x58,0x59,0x5A,0x63,0x64,0x65,0x66,0x67,0x68,
            0x69,0x6A,0x73,0x74,0x75,0x76,0x77,0x78,0x79,0x7A,0x82,0x83,0x84,0x85,0x86,0x87,
            0x88,0x89,0x8A,0x92,0x93,0x94,0x95,0x96,0x97,0x98,0x99,0x9A,0xA2,0xA3,0xA4,0xA5,
            0xA6,0xA7,0xA8,0xA9,0xAA,0xB2,0xB3,0xB4,0xB5,0xB6,0xB7,0xB8,0xB9,0xBA,0xC2,0xC3,
            0xC4,0xC5,0xC6,0xC7,0xC8,0xC9,0xCA,0xD2,0xD3,0xD4,0xD5,0xD6,0xD7,0xD8,0xD9,0xDA,
            0xE2,0xE3,0xE4,0xE5,0xE6,0xE7,0xE8,0xE9,0xEA,0xF2,0xF3,0xF4,0xF5,0xF6,0xF7,0xF8,
            0xF9,0xFA,
        };

        // 正規化した DCT 基底: A[u,x] = 0.5 * C(u) * cos((2x+1)uπ/16)、C(0)=1/√2。
        private static readonly double[] Basis = BuildBasis();

        private static double[] BuildBasis()
        {
            var a = new double[64];
            for (int u = 0; u < 8; u++)
            {
                double cu = u == 0 ? 1.0 / Math.Sqrt(2.0) : 1.0;
                for (int x = 0; x < 8; x++)
                {
                    a[u * 8 + x] = 0.5 * cu * Math.Cos((2 * x + 1) * u * Math.PI / 16.0);
                }
            }
            return a;
        }

        /// <summary>RGBA8(width×height, 左上原点)を baseline JPEG へエンコードする。</summary>
        public static byte[] EncodeRgba(byte[] rgba, int width, int height, int quality = 80)
        {
            if (width <= 0 || height <= 0)
            {
                throw new ArgumentException("width/height must be positive.");
            }

            int[] lumaQ = ScaleQuant(LumaQuant, quality);
            int[] chromaQ = ScaleQuant(ChromaQuant, quality);

            (ushort code, byte len)[] dcLuma = BuildHuff(DcLumaBits, DcLumaVals);
            (ushort code, byte len)[] acLuma = BuildHuff(AcLumaBits, AcLumaVals);
            (ushort code, byte len)[] dcChroma = BuildHuff(DcChromaBits, DcChromaVals);
            (ushort code, byte len)[] acChroma = BuildHuff(AcChromaBits, AcChromaVals);

            var outp = new List<byte>(1024 + width * height / 2);
            WriteHeaders(outp, width, height, lumaQ, chromaQ);

            var bw = new BitWriter(outp);
            var y = new double[64];
            var cb = new double[64];
            var cr = new double[64];
            int dcY = 0, dcCb = 0, dcCr = 0;

            for (int by = 0; by < height; by += 8)
            {
                for (int bx = 0; bx < width; bx += 8)
                {
                    // 8x8 ブロックを取り出して YCbCr(レベルシフト済み)へ。端はクランプで複製。
                    for (int dy = 0; dy < 8; dy++)
                    {
                        int sy = Math.Min(by + dy, height - 1);
                        for (int dx = 0; dx < 8; dx++)
                        {
                            int sx = Math.Min(bx + dx, width - 1);
                            int s = (sy * width + sx) * 4;
                            double r = rgba[s], g = rgba[s + 1], b = rgba[s + 2];
                            int i = dy * 8 + dx;
                            y[i] = 0.299 * r + 0.587 * g + 0.114 * b - 128.0;
                            cb[i] = -0.168736 * r - 0.331264 * g + 0.5 * b;
                            cr[i] = 0.5 * r - 0.418688 * g - 0.081312 * b;
                        }
                    }

                    dcY = EncodeBlock(ref bw, y, lumaQ, dcY, dcLuma, acLuma);
                    dcCb = EncodeBlock(ref bw, cb, chromaQ, dcCb, dcChroma, acChroma);
                    dcCr = EncodeBlock(ref bw, cr, chromaQ, dcCr, dcChroma, acChroma);
                }
            }

            bw.Flush();
            outp.Add(0xFF);
            outp.Add(0xD9); // EOI
            return outp.ToArray();
        }

        // 1 ブロックを DCT → 量子化 → ジグザグ → ハフマン符号化。戻り値は次ブロック用の DC 予測値。
        private static int EncodeBlock(ref BitWriter bw, double[] block, int[] quant, int dcPred,
            (ushort code, byte len)[] dc, (ushort code, byte len)[] ac)
        {
            Span<int> zz = stackalloc int[64];
            Span<double> tmp = stackalloc double[64];

            // 縦方向 DCT: tmp[v,x] = Σ_y A[v,y] block[y,x]
            for (int v = 0; v < 8; v++)
            {
                for (int x = 0; x < 8; x++)
                {
                    double sum = 0;
                    for (int yy = 0; yy < 8; yy++)
                    {
                        sum += Basis[v * 8 + yy] * block[yy * 8 + x];
                    }
                    tmp[v * 8 + x] = sum;
                }
            }
            // 横方向 DCT + 量子化を自然順 coeff に。ジグザグへ並べ替え。
            for (int v = 0; v < 8; v++)
            {
                for (int u = 0; u < 8; u++)
                {
                    double sum = 0;
                    for (int x = 0; x < 8; x++)
                    {
                        sum += Basis[u * 8 + x] * tmp[v * 8 + x];
                    }
                    int nat = v * 8 + u;
                    double q = sum / quant[nat];
                    zz[nat] = (int)Math.Round(q, MidpointRounding.AwayFromZero);
                }
            }

            // DC(差分)
            int diff = zz[0] - dcPred;
            (int size, int bits) = Magnitude(diff);
            bw.WriteHuff(dc[size]);
            if (size > 0)
            {
                bw.WriteBits(bits, size);
            }

            // AC(ジグザグ順で run-length + ハフマン)
            int run = 0;
            for (int k = 1; k < 64; k++)
            {
                int coeff = zz[ZigZag[k]];
                if (coeff == 0)
                {
                    run++;
                    continue;
                }
                while (run > 15)
                {
                    bw.WriteHuff(ac[0xF0]); // ZRL(16 個の 0)
                    run -= 16;
                }
                (int s, int b) = Magnitude(coeff);
                bw.WriteHuff(ac[(run << 4) | s]);
                bw.WriteBits(b, s);
                run = 0;
            }
            if (run > 0)
            {
                bw.WriteHuff(ac[0x00]); // EOB
            }
            return zz[0];
        }

        // 値 v(符号付き)のカテゴリ(ビット数)と、s ビットで書く値表現。
        private static (int size, int bits) Magnitude(int v)
        {
            int m = v < 0 ? -v : v;
            int s = 0;
            while (m > 0)
            {
                s++;
                m >>= 1;
            }
            int bits = v >= 0 ? v : v + (1 << s) - 1; // 負は 1 の補数(JPEG 規約)
            return (s, bits);
        }

        // ===== ヘッダ =====

        private static void WriteHeaders(List<byte> o, int width, int height, int[] lumaQ, int[] chromaQ)
        {
            // SOI
            o.Add(0xFF); o.Add(0xD8);

            // APP0 (JFIF)
            o.Add(0xFF); o.Add(0xE0);
            U16(o, 16);
            o.Add((byte)'J'); o.Add((byte)'F'); o.Add((byte)'I'); o.Add((byte)'F'); o.Add(0);
            o.Add(1); o.Add(1);       // version 1.1
            o.Add(0);                 // units = none
            U16(o, 1); U16(o, 1);     // density 1:1
            o.Add(0); o.Add(0);       // no embedded thumbnail

            // DQT(2 表、ジグザグ順で格納)
            WriteQuant(o, 0, lumaQ);
            WriteQuant(o, 1, chromaQ);

            // SOF0(baseline, 3 成分 4:4:4)
            o.Add(0xFF); o.Add(0xC0);
            U16(o, 17);
            o.Add(8);                 // 精度
            U16(o, height); U16(o, width);
            o.Add(3);                 // 成分数
            o.Add(1); o.Add(0x11); o.Add(0); // Y : 1x1, 量子化表 0
            o.Add(2); o.Add(0x11); o.Add(1); // Cb: 1x1, 量子化表 1
            o.Add(3); o.Add(0x11); o.Add(1); // Cr: 1x1, 量子化表 1

            // DHT(4 表)
            WriteHuffTable(o, 0x00, DcLumaBits, DcLumaVals);
            WriteHuffTable(o, 0x10, AcLumaBits, AcLumaVals);
            WriteHuffTable(o, 0x01, DcChromaBits, DcChromaVals);
            WriteHuffTable(o, 0x11, AcChromaBits, AcChromaVals);

            // SOS
            o.Add(0xFF); o.Add(0xDA);
            U16(o, 12);
            o.Add(3);
            o.Add(1); o.Add(0x00);    // Y  : DC0/AC0
            o.Add(2); o.Add(0x11);    // Cb : DC1/AC1
            o.Add(3); o.Add(0x11);    // Cr : DC1/AC1
            o.Add(0); o.Add(0x3F); o.Add(0); // Ss=0, Se=63, Ah/Al=0
        }

        private static void WriteQuant(List<byte> o, int id, int[] quantNatural)
        {
            o.Add(0xFF); o.Add(0xDB);
            U16(o, 2 + 1 + 64);
            o.Add((byte)id); // 精度 0(8bit) | id
            for (int k = 0; k < 64; k++)
            {
                o.Add((byte)quantNatural[ZigZag[k]]);
            }
        }

        private static void WriteHuffTable(List<byte> o, int classId, byte[] bits, byte[] vals)
        {
            o.Add(0xFF); o.Add(0xC4);
            U16(o, 2 + 1 + 16 + vals.Length);
            o.Add((byte)classId);
            o.AddRange(bits);
            o.AddRange(vals);
        }

        private static void U16(List<byte> o, int v)
        {
            o.Add((byte)((v >> 8) & 0xFF));
            o.Add((byte)(v & 0xFF));
        }

        // ===== 量子化スケール / ハフマン表構築 =====

        private static int[] ScaleQuant(int[] baseTable, int quality)
        {
            int q = Math.Clamp(quality, 1, 100);
            int scale = q < 50 ? 5000 / q : 200 - q * 2;
            var t = new int[64];
            for (int i = 0; i < 64; i++)
            {
                t[i] = Math.Clamp((baseTable[i] * scale + 50) / 100, 1, 255);
            }
            return t;
        }

        // 標準の (counts[16], values) からシンボル → (code, length) の表を作る(正準ハフマン)。
        private static (ushort code, byte len)[] BuildHuff(byte[] bits, byte[] vals)
        {
            var table = new (ushort, byte)[256];
            int code = 0;
            int k = 0;
            for (int len = 1; len <= 16; len++)
            {
                for (int i = 0; i < bits[len - 1]; i++)
                {
                    table[vals[k]] = ((ushort)code, (byte)len);
                    code++;
                    k++;
                }
                code <<= 1;
            }
            return table;
        }

        // MSB 先頭でビットを詰め、0xFF は 0x00 でスタッフする JPEG エントロピー用ビットライタ。
        private struct BitWriter
        {
            private readonly List<byte> _out;
            private int _acc;
            private int _nbits;

            public BitWriter(List<byte> output)
            {
                _out = output;
                _acc = 0;
                _nbits = 0;
            }

            public void WriteBits(int value, int size)
            {
                for (int i = size - 1; i >= 0; i--)
                {
                    _acc = (_acc << 1) | ((value >> i) & 1);
                    _nbits++;
                    if (_nbits == 8)
                    {
                        EmitByte((byte)_acc);
                        _acc = 0;
                        _nbits = 0;
                    }
                }
            }

            public void WriteHuff((ushort code, byte len) c) => WriteBits(c.code, c.len);

            public void Flush()
            {
                if (_nbits > 0)
                {
                    // 残りは 1 で埋める(JPEG 規約)。
                    while (_nbits < 8)
                    {
                        _acc = (_acc << 1) | 1;
                        _nbits++;
                    }
                    EmitByte((byte)_acc);
                    _acc = 0;
                    _nbits = 0;
                }
            }

            private void EmitByte(byte b)
            {
                _out.Add(b);
                if (b == 0xFF)
                {
                    _out.Add(0x00); // マーカー誤認防止のバイトスタッフ
                }
            }
        }
    }
}
