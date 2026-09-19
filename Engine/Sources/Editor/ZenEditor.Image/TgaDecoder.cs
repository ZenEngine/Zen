namespace ZenEditor.Image
{
    /// <summary>画像の軽量メタ(フル decode 不要。寸法・アルファ有無)。</summary>
    public readonly record struct ImageInfo(int Width, int Height, bool HasAlpha);

    /// <summary>
    /// デコード済み画像。左上原点・行優先で、<b>元ファイルのチャンネル数とビット深度を保つ</b>
    /// (長さ = Width*Height*BytesPerPixel(<see cref="Format"/>))。8bit 4ch へ潰すのは cook 側。
    /// </summary>
    public sealed class DecodedImage
    {
        public required int Width { get; init; }
        public required int Height { get; init; }
        public required byte[] Pixels { get; init; }

        /// <summary>ピクセル形式。省略時は従来どおり RGBA8。</summary>
        public TextureSourceFormat Format { get; init; } = TextureSourceFormat.RGBA8;

        /// <summary>RGBA8 の 4ch ビューを得る(形式が違えば変換した新しい配列)。サムネイル・内容判定用。</summary>
        public byte[] ToRgba8() => ImageConvert.ToRgba8(Pixels, Width, Height, Format);
    }

    /// <summary>
    /// TGA(Truevision/TARGA)デコーダ。重いコーデックが無い(raw か RLE のみ)ため、
    /// マネージドで native 並み。reflection ゼロ・Span ベースで Native AOT にそのまま載る。
    ///
    /// 対応: truecolor(15/16/24/32bit BGR(A))・grayscale(8bit)・color-mapped(8bit index)、
    ///       無圧縮 / RLE、上下・左右の原点ビット。出力は常に RGBA8・左上原点。
    /// </summary>
    public static class TgaDecoder
    {
        private const int HeaderSize = 18;

        /// <summary>ヘッダ(18B)だけ読んで寸法等を得る。フル decode しない。</summary>
        public static bool TryReadInfo(ReadOnlySpan<byte> source, out ImageInfo info)
        {
            info = default;
            if (source.Length < HeaderSize)
            {
                return false;
            }
            int width = source[12] | (source[13] << 8);
            int height = source[14] | (source[15] << 8);
            int depth = source[16];
            byte descriptor = source[17];
            if (width <= 0 || height <= 0)
            {
                return false;
            }
            // アルファは「32bit ソース **かつ** ディスクリプタの attribute bits > 0」のときだけ存在する。
            // 32bit だけを見ると、attribute bits 0 でアルファ全面 0 の TGA を「透明」と誤判定する。
            int alphaDepth = source[1] == 1 ? source[7] : depth; // color-map ならエントリのビット数
            info = new ImageInfo(width, height, alphaDepth == 32 && (descriptor & 0x0F) != 0);
            return true;
        }

        /// <summary>RGBA8・左上原点へデコードする。壊れた/未対応データなら false。</summary>
        public static bool TryDecode(ReadOnlySpan<byte> source, out DecodedImage? image)
        {
            image = null;
            if (source.Length < HeaderSize)
            {
                return false;
            }

            int idLength = source[0];
            int colorMapType = source[1];
            int imageType = source[2];
            int cmapFirst = source[3] | (source[4] << 8);
            int cmapLength = source[5] | (source[6] << 8);
            int cmapEntryBits = source[7];
            int width = source[12] | (source[13] << 8);
            int height = source[14] | (source[15] << 8);
            int depth = source[16];
            byte descriptor = source[17];

            if (width <= 0 || height <= 0)
            {
                return false;
            }

            bool rle = imageType is 9 or 10 or 11;
            // 1=indexed, 2=truecolor, 3=grayscale(9/10/11 はそれぞれの RLE 版)
            int baseType = imageType switch { 1 or 9 => 1, 2 or 10 => 2, 3 or 11 => 3, _ => 0 };
            if (baseType == 0)
            {
                return false;
            }

            int srcBpp = (depth + 7) / 8;
            if (srcBpp is < 1 or > 4)
            {
                return false;
            }

            int offset = HeaderSize + idLength;

            // カラーマップ(あれば RGBA8 へ展開)。
            byte[]? palette = null;
            if (colorMapType == 1 && cmapLength > 0)
            {
                int entryBytes = (cmapEntryBits + 7) / 8;
                int cmapBytes = cmapLength * entryBytes;
                if (offset + cmapBytes > source.Length)
                {
                    return false;
                }
                palette = new byte[cmapLength * 4];
                for (int i = 0; i < cmapLength; i++)
                {
                    ConvertColor(source.Slice(offset + i * entryBytes, entryBytes), cmapEntryBits, palette.AsSpan(i * 4));
                }
                offset += cmapBytes;
            }

            if (baseType == 1 && palette == null)
            {
                return false; // indexed なのにパレットが無い
            }

            int pixelCount = width * height;
            byte[] pixels = new byte[pixelCount * 4];

            // 格納順(ファイル先頭行から)に RGBA8 を埋める。
            if (rle)
            {
                if (!DecodeRle(source, offset, srcBpp, depth, baseType, palette, cmapFirst, pixels, pixelCount))
                {
                    return false;
                }
            }
            else
            {
                if ((long)offset + (long)pixelCount * srcBpp > source.Length)
                {
                    return false;
                }
                for (int i = 0; i < pixelCount; i++)
                {
                    WriteRgba(source.Slice(offset + i * srcBpp, srcBpp), depth, baseType, palette, cmapFirst, pixels.AsSpan(i * 4));
                }
            }

            // アルファの有効性を正規化してから向きを直す(順序はどちらでもよいが、走査は 1 回で済ませる)。
            NormalizeAlpha(pixels, baseType == 1 ? cmapEntryBits : depth, descriptor & 0x0F);

            // 原点ビットで正規化(bit5=上原点なら反転不要、bit4=右→左)。
            ApplyOrientation(pixels, width, height, topOrigin: (descriptor & 0x20) != 0, rightToLeft: (descriptor & 0x10) != 0);

            // グレースケール(8bit)は 1ch のまま返す。RLE/向き補正の経路は RGBA8 で共通化してあるので、
            // 最後に畳む(R=G=B なので情報は落ちない)。cook 側が BC4 を選べる形。
            if (baseType == 3 && depth == 8)
            {
                byte[] gray = new byte[pixelCount];
                for (int i = 0; i < pixelCount; i++)
                {
                    gray[i] = pixels[i * 4];
                }
                image = new DecodedImage
                {
                    Width = width,
                    Height = height,
                    Pixels = gray,
                    Format = TextureSourceFormat.G8,
                };
                return true;
            }

            image = new DecodedImage { Width = width, Height = height, Pixels = pixels };
            return true;
        }

        private static bool DecodeRle(
            ReadOnlySpan<byte> source, int offset, int srcBpp, int depth, int baseType,
            byte[]? palette, int cmapFirst, byte[] pixels, int pixelCount)
        {
            int produced = 0;
            int pos = offset;
            Span<byte> one = stackalloc byte[4];
            while (produced < pixelCount)
            {
                if (pos >= source.Length)
                {
                    return false;
                }
                byte packet = source[pos++];
                int count = (packet & 0x7F) + 1;
                if (produced + count > pixelCount)
                {
                    count = pixelCount - produced; // 防御的クランプ
                }

                if ((packet & 0x80) != 0)
                {
                    // RLE パケット: 1 ピクセルを count 回。
                    if (pos + srcBpp > source.Length)
                    {
                        return false;
                    }
                    WriteRgba(source.Slice(pos, srcBpp), depth, baseType, palette, cmapFirst, one);
                    pos += srcBpp;
                    for (int i = 0; i < count; i++)
                    {
                        one.CopyTo(pixels.AsSpan((produced + i) * 4));
                    }
                }
                else
                {
                    // raw パケット: count 個のリテラルピクセル。
                    if (pos + count * srcBpp > source.Length)
                    {
                        return false;
                    }
                    for (int i = 0; i < count; i++)
                    {
                        WriteRgba(source.Slice(pos + i * srcBpp, srcBpp), depth, baseType, palette, cmapFirst, pixels.AsSpan((produced + i) * 4));
                    }
                    pos += count * srcBpp;
                }
                produced += count;
            }
            return true;
        }

        /// <summary>
        /// アルファチャンネルの有効性を正規化する(無効なら全画素を不透明にする)。
        /// <para>
        /// TGA のアルファは 32bit ソースであることに加えて、ヘッダ 17 バイト目の下位 4bit
        /// (attribute bits)が &gt; 0 であることが条件。attribute bits = 0 の 4 バイト目は
        /// 未定義で、仕様上は無視しなければならない。書き出し側がここを 0 のままアルファへ 0 を
        /// 詰める例が多く(接空間ノーマルマップの .tga で頻出)、そのまま読むと画像全体が
        /// 透明になる。
        /// </para>
        /// <para>
        /// さらに、attribute bits が立っていてもアルファが全面 0 のものは書き出し側の事故として
        /// 不透明扱いにする(全面 0 のアルファに意味のある画像は存在しない)。
        /// </para>
        /// </summary>
        private static void NormalizeAlpha(byte[] pixels, int alphaDepth, int attributeBits)
        {
            if (alphaDepth != 32)
            {
                return; // 24/16/8bit はデコード時点で 255 済み
            }
            bool valid = attributeBits > 0;
            if (valid)
            {
                valid = false;
                for (int i = 3; i < pixels.Length; i += 4)
                {
                    if (pixels[i] != 0) { valid = true; break; }
                }
            }
            if (valid)
            {
                return;
            }
            for (int i = 3; i < pixels.Length; i += 4)
            {
                pixels[i] = 255;
            }
        }

        // 1 ソースピクセル → RGBA8。
        private static void WriteRgba(ReadOnlySpan<byte> src, int depth, int baseType, byte[]? palette, int cmapFirst, Span<byte> dst)
        {
            switch (baseType)
            {
                case 1: // indexed
                    {
                        int index = (depth == 16 ? (src[0] | (src[1] << 8)) : src[0]) - cmapFirst;
                        int p = index * 4;
                        if (palette != null && (uint)p + 4 <= (uint)palette.Length)
                        {
                            palette.AsSpan(p, 4).CopyTo(dst);
                        }
                        else
                        {
                            dst[0] = dst[1] = dst[2] = 0;
                            dst[3] = 255;
                        }
                        break;
                    }
                case 3: // grayscale
                    {
                        byte g = src[0];
                        dst[0] = g;
                        dst[1] = g;
                        dst[2] = g;
                        dst[3] = 255;
                        break;
                    }
                default: // truecolor
                    ConvertColor(src, depth, dst);
                    break;
            }
        }

        // BGR(A)/16bit(5551) を RGBA8 へ。truecolor 画素・パレットエントリ共用。
        private static void ConvertColor(ReadOnlySpan<byte> src, int bits, Span<byte> dst)
        {
            switch (bits)
            {
                case 32:
                    dst[0] = src[2];
                    dst[1] = src[1];
                    dst[2] = src[0];
                    dst[3] = src[3];
                    break;
                case 24:
                    dst[0] = src[2];
                    dst[1] = src[1];
                    dst[2] = src[0];
                    dst[3] = 255;
                    break;
                case 15:
                case 16:
                    {
                        int v = src[0] | (src[1] << 8);
                        int r5 = (v >> 10) & 31, g5 = (v >> 5) & 31, b5 = v & 31;
                        dst[0] = (byte)((r5 << 3) | (r5 >> 2));
                        dst[1] = (byte)((g5 << 3) | (g5 >> 2));
                        dst[2] = (byte)((b5 << 3) | (b5 >> 2));
                        dst[3] = 255; // attribute ビットは不定なので不透明扱い
                        break;
                    }
                case 8:
                    dst[0] = dst[1] = dst[2] = src[0];
                    dst[3] = 255;
                    break;
                default:
                    dst[0] = dst[1] = dst[2] = 0;
                    dst[3] = 255;
                    break;
            }
        }

        private static void ApplyOrientation(byte[] pixels, int width, int height, bool topOrigin, bool rightToLeft)
        {
            if (rightToLeft)
            {
                for (int y = 0; y < height; y++)
                {
                    int rowStart = y * width * 4;
                    for (int x = 0; x < width / 2; x++)
                    {
                        SwapPixels(pixels, rowStart + x * 4, rowStart + (width - 1 - x) * 4);
                    }
                }
            }
            if (!topOrigin)
            {
                int rowBytes = width * 4;
                byte[] tmp = new byte[rowBytes];
                for (int y = 0; y < height / 2; y++)
                {
                    int top = y * rowBytes;
                    int bottom = (height - 1 - y) * rowBytes;
                    Array.Copy(pixels, top, tmp, 0, rowBytes);
                    Array.Copy(pixels, bottom, pixels, top, rowBytes);
                    Array.Copy(tmp, 0, pixels, bottom, rowBytes);
                }
            }
        }

        private static void SwapPixels(byte[] p, int a, int b)
        {
            for (int i = 0; i < 4; i++)
            {
                (p[a + i], p[b + i]) = (p[b + i], p[a + i]);
            }
        }
    }
}
