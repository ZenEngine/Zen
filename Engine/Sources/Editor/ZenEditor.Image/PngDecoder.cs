using System.Buffers.Binary;
using System.IO.Compression;

namespace ZenEditor.Image
{
    /// <summary>
    /// PNG デコーダ。zlib 解凍は .NET 標準の <see cref="ZLibStream"/> を使うため、
    /// マネージドのみで外部コーデック依存なし(TgaDecoder と同じ方針)。
    ///
    /// 対応: ビット深度 8/16(全カラータイプ)と 1/2/4(gray・palette。PNG 仕様で許されるのはこの 2 つだけ)、
    ///       カラータイプ 0(gray)/2(RGB)/3(palette)/4(gray+alpha)/6(RGBA)、フィルタ 0-4、tRNS(パレット透過)。
    /// 非対応: インターレース(Adam7)。
    /// 出力は左上原点で、<b>元の深度とチャンネル数を保つ</b>(gray=G8/G16・16bit カラー=RGBA16・他=RGBA8)。
    /// 1/2/4bit の gray は G8 へ伸長する(0..2^n-1 → 0..255。1bit のマスク・メタリック等)。
    /// 8bit 4ch へ潰すのは cook の符号化時点。
    /// </summary>
    public static class PngDecoder
    {
        private static ReadOnlySpan<byte> Signature => new byte[] { 0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A };

        /// <summary>IHDR だけ読んで寸法等を得る。フル decode しない。</summary>
        public static bool TryReadInfo(ReadOnlySpan<byte> source, out ImageInfo info)
        {
            info = default;
            // 署名(8B) + IHDR チャンク(長さ4 + "IHDR"4 + データ13 + CRC4)
            if (source.Length < 8 + 25 || !source[..8].SequenceEqual(Signature))
            {
                return false;
            }
            ReadOnlySpan<byte> ihdr = source.Slice(16, 13);
            int width = BinaryPrimitives.ReadInt32BigEndian(ihdr);
            int height = BinaryPrimitives.ReadInt32BigEndian(ihdr[4..]);
            int colorType = ihdr[9];
            if (width <= 0 || height <= 0)
            {
                return false;
            }
            info = new ImageInfo(width, height, colorType is 4 or 6);
            return true;
        }

        /// <summary>RGBA8・左上原点へデコードする。壊れた/未対応データなら false。</summary>
        public static bool TryDecode(ReadOnlySpan<byte> source, out DecodedImage? image)
        {
            image = null;
            if (source.Length < 8 + 25 || !source[..8].SequenceEqual(Signature))
            {
                return false;
            }

            int width = 0;
            int height = 0;
            int bitDepth = 0;
            int colorType = 0;
            byte[]? palette = null;      // RGB triplets
            byte[]? paletteAlpha = null; // tRNS(パレット毎のアルファ)
            using var compressed = new MemoryStream();

            // ---- チャンク走査(IHDR/PLTE/tRNS/IDAT を拾い、IDAT は連結する)。 ----
            int offset = 8;
            bool sawEnd = false;
            while (offset + 8 <= source.Length)
            {
                int length = BinaryPrimitives.ReadInt32BigEndian(source[offset..]);
                if (length < 0 || offset + 12 + length > source.Length)
                {
                    return false;
                }
                ReadOnlySpan<byte> type = source.Slice(offset + 4, 4);
                ReadOnlySpan<byte> data = source.Slice(offset + 8, length);

                if (type.SequenceEqual("IHDR"u8))
                {
                    if (length != 13)
                    {
                        return false;
                    }
                    width = BinaryPrimitives.ReadInt32BigEndian(data);
                    height = BinaryPrimitives.ReadInt32BigEndian(data[4..]);
                    bitDepth = data[8];
                    colorType = data[9];
                    int interlace = data[12];
                    // PNG 仕様の組み合わせ: gray = 1/2/4/8/16、palette = 1/2/4/8、それ以外 = 8/16。
                    bool depthAllowed = colorType switch
                    {
                        0 => bitDepth is 1 or 2 or 4 or 8 or 16,
                        3 => bitDepth is 1 or 2 or 4 or 8,
                        2 or 4 or 6 => bitDepth is 8 or 16,
                        _ => false,
                    };
                    if (width <= 0 || height <= 0 || !depthAllowed || interlace != 0)
                    {
                        return false; // インターレースは未対応(用途上不要)
                    }
                }
                else if (type.SequenceEqual("PLTE"u8))
                {
                    palette = data.ToArray();
                }
                else if (type.SequenceEqual("tRNS"u8))
                {
                    if (colorType == 3)
                    {
                        paletteAlpha = data.ToArray();
                    }
                }
                else if (type.SequenceEqual("IDAT"u8))
                {
                    compressed.Write(data);
                }
                else if (type.SequenceEqual("IEND"u8))
                {
                    sawEnd = true;
                    break;
                }
                offset += 12 + length; // 長さ + type + data + CRC(CRC は検証しない)
            }
            if (!sawEnd || width == 0 || compressed.Length == 0 || (colorType == 3 && palette == null))
            {
                return false;
            }

            // ---- 出力形式を決める(元の深度/チャンネル数を保つ)。 ----
            // gray(0)は 1ch のまま G8/G16。gray+alpha(4)と RGB(2)/RGBA(6)は 4ch へ広げ、16bit なら RGBA16。
            // palette(3)は 8bit RGBA 固定。8bit へ潰すのは cook の符号化時点。
            TextureSourceFormat outFormat = colorType switch
            {
                0 => bitDepth == 16 ? TextureSourceFormat.G16 : TextureSourceFormat.G8,
                3 => TextureSourceFormat.RGBA8,
                _ => bitDepth == 16 ? TextureSourceFormat.RGBA16 : TextureSourceFormat.RGBA8,
            };
            int outBpp = TextureSourceFormatInfo.BytesPerPixel(outFormat);
            // 展開後は 1bit パレットで元の 32 倍になる。int で掛けると巡回するので long で上限を見る。
            long outSize = (long)width * height * outBpp;
            if (outSize > Array.MaxLength)
            {
                return false;
            }

            // ---- IDAT(zlib)を解凍する。 ----
            int channels = colorType switch { 0 => 1, 2 => 3, 3 => 1, 4 => 2, _ => 4 };
            int bytesPerSample = Math.Max(1, bitDepth / 8);
            // フィルタの「左の画素」の距離。1 画素が 1 バイトに満たない深度では 1 バイト(PNG 仕様)。
            int bytesPerPixel = Math.Max(1, channels * bitDepth / 8);
            // 行のバイト数(1/2/4bit は 1 バイトに複数画素が詰まるので切り上げ)。
            int stride = (int)(((long)width * channels * bitDepth + 7) / 8);
            bool subByte = bitDepth < 8;
            long expected = (long)(stride + 1) * height;
            if (expected > int.MaxValue)
            {
                return false;
            }
            byte[] raw = new byte[(int)expected];
            try
            {
                compressed.Position = 0;
                using var inflate = new ZLibStream(compressed, CompressionMode.Decompress, leaveOpen: true);
                int total = 0;
                while (total < raw.Length)
                {
                    int read = inflate.Read(raw, total, raw.Length - total);
                    if (read <= 0)
                    {
                        break;
                    }
                    total += read;
                }
                if (total != raw.Length)
                {
                    return false;
                }
            }
            catch (InvalidDataException)
            {
                return false;
            }

            // ---- スキャンラインのフィルタを解く(0=None 1=Sub 2=Up 3=Average 4=Paeth)。 ----
            byte[] pixels = new byte[outSize];
            byte[] previous = new byte[stride];
            byte[] current = new byte[stride];
            for (int y = 0; y < height; ++y)
            {
                int lineStart = y * (stride + 1);
                byte filter = raw[lineStart];
                var line = raw.AsSpan(lineStart + 1, stride);
                switch (filter)
                {
                    case 0:
                        line.CopyTo(current);
                        break;
                    case 1:
                        for (int i = 0; i < stride; ++i)
                        {
                            int left = i >= bytesPerPixel ? current[i - bytesPerPixel] : 0;
                            current[i] = (byte)(line[i] + left);
                        }
                        break;
                    case 2:
                        for (int i = 0; i < stride; ++i)
                        {
                            current[i] = (byte)(line[i] + previous[i]);
                        }
                        break;
                    case 3:
                        for (int i = 0; i < stride; ++i)
                        {
                            int left = i >= bytesPerPixel ? current[i - bytesPerPixel] : 0;
                            current[i] = (byte)(line[i] + ((left + previous[i]) >> 1));
                        }
                        break;
                    case 4:
                        for (int i = 0; i < stride; ++i)
                        {
                            int a = i >= bytesPerPixel ? current[i - bytesPerPixel] : 0;
                            int b = previous[i];
                            int c = i >= bytesPerPixel ? previous[i - bytesPerPixel] : 0;
                            current[i] = (byte)(line[i] + Paeth(a, b, c));
                        }
                        break;
                    default:
                        return false;
                }

                // ---- 出力形式へ書き出す。PNG のサンプルはビッグエンディアン、こちらはリトルエンディアン。 ----
                int row = y * width * outBpp;
                bool wide = bitDepth == 16;
                if (subByte)
                {
                    // 1/2/4bit: 1 バイトに上位ビットから画素が詰まっている。gray は 0..255 へ伸長、palette はインデックス。
                    int max = (1 << bitDepth) - 1;
                    for (int x = 0; x < width; ++x)
                    {
                        int bit = x * bitDepth;
                        int sample = (current[bit >> 3] >> (8 - bitDepth - (bit & 7))) & max;
                        int dst = row + x * outBpp;
                        if (colorType == 0)
                        {
                            pixels[dst] = (byte)(sample * 255 / max);
                            continue;
                        }
                        int p = sample * 3;
                        if (palette == null || p + 2 >= palette.Length)
                        {
                            return false;
                        }
                        pixels[dst + 0] = palette[p];
                        pixels[dst + 1] = palette[p + 1];
                        pixels[dst + 2] = palette[p + 2];
                        pixels[dst + 3] = paletteAlpha != null && sample < paletteAlpha.Length ? paletteAlpha[sample] : (byte)255;
                    }
                    (previous, current) = (current, previous);
                    continue;
                }
                for (int x = 0; x < width; ++x)
                {
                    int src = x * bytesPerPixel;
                    int dst = row + x * outBpp;
                    switch (colorType)
                    {
                        case 0: // grayscale: 1ch のまま
                            if (wide)
                            {
                                pixels[dst + 0] = current[src + 1];
                                pixels[dst + 1] = current[src];
                            }
                            else
                            {
                                pixels[dst] = current[src];
                            }
                            break;
                        case 2: // RGB → 4ch(A = 最大値)
                            WriteSample(pixels, dst + 0 * (wide ? 2 : 1), current, src, wide);
                            WriteSample(pixels, dst + 1 * (wide ? 2 : 1), current, src + bytesPerSample, wide);
                            WriteSample(pixels, dst + 2 * (wide ? 2 : 1), current, src + bytesPerSample * 2, wide);
                            WriteOpaque(pixels, dst + 3 * (wide ? 2 : 1), wide);
                            break;
                        case 3: // palette: 常に 8bit RGBA
                        {
                            int index = current[src];
                            int p = index * 3;
                            if (palette == null || p + 2 >= palette.Length)
                            {
                                return false;
                            }
                            pixels[dst + 0] = palette[p];
                            pixels[dst + 1] = palette[p + 1];
                            pixels[dst + 2] = palette[p + 2];
                            pixels[dst + 3] = paletteAlpha != null && index < paletteAlpha.Length ? paletteAlpha[index] : (byte)255;
                            break;
                        }
                        case 4: // gray + alpha → 4ch(グレーを RGB へ複製)
                        {
                            int step = wide ? 2 : 1;
                            WriteSample(pixels, dst + 0 * step, current, src, wide);
                            WriteSample(pixels, dst + 1 * step, current, src, wide);
                            WriteSample(pixels, dst + 2 * step, current, src, wide);
                            WriteSample(pixels, dst + 3 * step, current, src + bytesPerSample, wide);
                            break;
                        }
                        default: // 6: RGBA
                        {
                            int step = wide ? 2 : 1;
                            for (int c = 0; c < 4; ++c)
                            {
                                WriteSample(pixels, dst + c * step, current, src + bytesPerSample * c, wide);
                            }
                            break;
                        }
                    }
                }

                (previous, current) = (current, previous);
            }

            image = new DecodedImage { Width = width, Height = height, Pixels = pixels, Format = outFormat };
            return true;
        }

        /// <summary>1 サンプルを書く。16bit はビッグエンディアン → リトルエンディアンへ入れ替える。</summary>
        private static void WriteSample(byte[] dst, int dstIndex, byte[] src, int srcIndex, bool wide)
        {
            if (wide)
            {
                dst[dstIndex] = src[srcIndex + 1];
                dst[dstIndex + 1] = src[srcIndex];
            }
            else
            {
                dst[dstIndex] = src[srcIndex];
            }
        }

        /// <summary>アルファ欠落時の不透明値(8bit = 255 / 16bit = 65535)。</summary>
        private static void WriteOpaque(byte[] dst, int dstIndex, bool wide)
        {
            dst[dstIndex] = 0xFF;
            if (wide)
            {
                dst[dstIndex + 1] = 0xFF;
            }
        }

        private static int Paeth(int a, int b, int c)
        {
            int p = a + b - c;
            int pa = Math.Abs(p - a);
            int pb = Math.Abs(p - b);
            int pc = Math.Abs(p - c);
            return pa <= pb && pa <= pc ? a : pb <= pc ? b : c;
        }
    }
}
