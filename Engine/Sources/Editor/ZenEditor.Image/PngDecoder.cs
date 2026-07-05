using System.Buffers.Binary;
using System.IO.Compression;

namespace ZenEditor.Image
{
    /// <summary>
    /// PNG デコーダ。zlib 解凍は .NET 標準の <see cref="ZLibStream"/> を使うため、
    /// マネージドのみで外部コーデック依存なし(TgaDecoder と同じ方針)。
    ///
    /// 対応: ビット深度 8(16bit は上位バイトへ切り詰め)、カラータイプ 0(gray)/2(RGB)/3(palette)/
    ///       4(gray+alpha)/6(RGBA)、フィルタ 0-4、tRNS(パレット透過)。
    /// 非対応: インターレース(Adam7)、1/2/4bit 深度。出力は常に RGBA8・左上原点。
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
                    if (width <= 0 || height <= 0
                        || (bitDepth != 8 && bitDepth != 16)
                        || colorType is not (0 or 2 or 3 or 4 or 6)
                        || (colorType == 3 && bitDepth != 8)
                        || interlace != 0)
                    {
                        return false; // 1/2/4bit・インターレースは未対応(用途上不要)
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

            // ---- IDAT(zlib)を解凍する。 ----
            int channels = colorType switch { 0 => 1, 2 => 3, 3 => 1, 4 => 2, _ => 4 };
            int bytesPerSample = bitDepth / 8;
            int bytesPerPixel = channels * bytesPerSample;
            int stride = width * bytesPerPixel;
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
            byte[] pixels = new byte[width * height * 4];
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

                // ---- RGBA8 へ変換(16bit は上位バイト採用)。 ----
                int row = y * width * 4;
                for (int x = 0; x < width; ++x)
                {
                    int src = x * bytesPerPixel;
                    int dst = row + x * 4;
                    switch (colorType)
                    {
                        case 0: // grayscale
                        {
                            byte g = current[src];
                            pixels[dst + 0] = g; pixels[dst + 1] = g; pixels[dst + 2] = g; pixels[dst + 3] = 255;
                            break;
                        }
                        case 2: // RGB
                            pixels[dst + 0] = current[src];
                            pixels[dst + 1] = current[src + bytesPerSample];
                            pixels[dst + 2] = current[src + bytesPerSample * 2];
                            pixels[dst + 3] = 255;
                            break;
                        case 3: // palette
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
                        case 4: // gray + alpha
                        {
                            byte g = current[src];
                            pixels[dst + 0] = g; pixels[dst + 1] = g; pixels[dst + 2] = g;
                            pixels[dst + 3] = current[src + bytesPerSample];
                            break;
                        }
                        default: // 6: RGBA
                            pixels[dst + 0] = current[src];
                            pixels[dst + 1] = current[src + bytesPerSample];
                            pixels[dst + 2] = current[src + bytesPerSample * 2];
                            pixels[dst + 3] = current[src + bytesPerSample * 3];
                            break;
                    }
                }

                (previous, current) = (current, previous);
            }

            image = new DecodedImage { Width = width, Height = height, Pixels = pixels };
            return true;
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
