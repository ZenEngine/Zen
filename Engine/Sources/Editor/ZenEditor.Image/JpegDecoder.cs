namespace ZenEditor.Image
{
    /// <summary>
    /// JPEG デコーダ。PngDecoder / TgaDecoder と同じ方針で、外部コーデック非依存の
    /// マネージド実装(reflection ゼロ・Native AOT 可)。
    ///
    /// 対応: baseline / extended sequential / progressive(いずれもハフマン・8bit)、任意の間引き比、
    ///       リスタートマーカ、グレースケール(1 成分)・YCbCr(3 成分)・Adobe CMYK/YCCK(4 成分)。
    /// 非対応: 算術符号化、12bit 精度、階層/ロスレスモード。出力は常に RGBA8・左上原点(アルファ 255)。
    /// </summary>
    public static class JpegDecoder
    {
        /// <summary>ジグザグ順(シーケンス位置 → 自然順インデックス)。</summary>
        private static readonly int[] ZigZag =
        {
             0,  1,  8, 16,  9,  2,  3, 10,
            17, 24, 32, 25, 18, 11,  4,  5,
            12, 19, 26, 33, 40, 48, 41, 34,
            27, 20, 13,  6,  7, 14, 21, 28,
            35, 42, 49, 56, 57, 50, 43, 36,
            29, 22, 15, 23, 30, 37, 44, 51,
            58, 59, 52, 45, 38, 31, 39, 46,
            53, 60, 61, 54, 47, 55, 62, 63,
        };

        /// <summary>IDCT の分離基底 Basis[u*8+x] = c(u)/2 * cos((2x+1)uπ/16)。</summary>
        private static readonly float[] Basis = BuildBasis();

        private static float[] BuildBasis()
        {
            var basis = new float[64];
            for (int u = 0; u < 8; u++)
            {
                double cu = u == 0 ? 1.0 / Math.Sqrt(2.0) : 1.0;
                for (int x = 0; x < 8; x++)
                {
                    basis[(u * 8) + x] = (float)(0.5 * cu * Math.Cos((((2 * x) + 1) * u * Math.PI) / 16.0));
                }
            }
            return basis;
        }

        /// <summary>SOF だけ読んで寸法等を得る。エントロピー符号は展開しない。</summary>
        public static bool TryReadInfo(ReadOnlySpan<byte> source, out ImageInfo info)
        {
            info = default;
            if (source.Length < 4 || source[0] != 0xFF || source[1] != 0xD8)
            {
                return false;
            }
            int offset = 2;
            while (offset + 2 <= source.Length)
            {
                if (source[offset] != 0xFF)
                {
                    offset++; // マーカ境界のパディングを読み飛ばす。
                    continue;
                }
                byte marker = source[offset + 1];
                if (marker is 0xFF or 0x00)
                {
                    offset++;
                    continue;
                }
                offset += 2;
                if (marker is 0xD8 or 0x01 || (marker >= 0xD0 && marker <= 0xD7))
                {
                    continue; // 長さを持たないマーカ。
                }
                if (marker is 0xD9 or 0xDA)
                {
                    return false; // SOF に到達せず画像終端/スキャンへ入った。
                }
                if (offset + 2 > source.Length)
                {
                    return false;
                }
                int length = (source[offset] << 8) | source[offset + 1];
                if (length < 2 || offset + length > source.Length)
                {
                    return false;
                }
                if (IsFrameMarker(marker))
                {
                    if (length < 8)
                    {
                        return false;
                    }
                    int height = (source[offset + 3] << 8) | source[offset + 4];
                    int width = (source[offset + 5] << 8) | source[offset + 6];
                    if (width <= 0 || height <= 0)
                    {
                        return false;
                    }
                    info = new ImageInfo(width, height, false); // JPEG にアルファは無い。
                    return true;
                }
                offset += length;
            }
            return false;
        }

        /// <summary>RGBA8・左上原点へデコードする。壊れた/未対応データなら false。</summary>
        public static bool TryDecode(ReadOnlySpan<byte> source, out DecodedImage? image)
        {
            image = null;
            try
            {
                image = Decode(source.ToArray());
            }
            catch (JpegFormatException)
            {
                return false;
            }
            catch (IndexOutOfRangeException)
            {
                return false; // 途中で切れたファイル。
            }
            catch (ArgumentOutOfRangeException)
            {
                return false;
            }
            catch (OutOfMemoryException)
            {
                return false;
            }
            return image is not null;
        }

        // ===== 内部表現 =====

        /// <summary>デコードを打ち切る内部例外(TryDecode が false に畳む)。</summary>
        private sealed class JpegFormatException : Exception
        {
            public JpegFormatException(string message) : base(message)
            {
            }
        }

        /// <summary>ハフマン表。spec の mincode/maxcode/valptr 方式で 1 ビットずつ復号する。</summary>
        private sealed class HuffmanTable
        {
            public readonly int[] MinCode = new int[17];
            public readonly int[] MaxCode = new int[17];
            public readonly int[] ValPtr = new int[17];
            public byte[] Values = [];
        }

        private sealed class Component
        {
            public int Id;
            public int H;                      // 水平サンプリング係数。
            public int V;                      // 垂直サンプリング係数。
            public int QuantIndex;
            public int DcTable;                // スキャン毎に更新される。
            public int AcTable;
            public int BlocksPerLine;          // 画像を覆うのに必要なブロック数。
            public int BlocksPerColumn;
            public int BlocksPerLineForMcu;    // MCU 境界まで切り上げた確保幅。
            public int BlocksPerColumnForMcu;
            public short[] Coefficients = [];  // 自然順(ジグザグ解除済み)の係数。
            public byte[] Samples = [];        // IDCT 後のサンプル面(幅 = BlocksPerLineForMcu*8)。
            public int Pred;                   // DC 予測値(スキャン内で持ち回る)。
        }

        /// <summary>対応するフレームヘッダか。SOF3/5-7/9-15(ロスレス・算術・階層)は非対応。</summary>
        private static bool IsFrameMarker(byte marker) => marker is 0xC0 or 0xC1 or 0xC2;

        private static DecodedImage Decode(byte[] source)
        {
            if (source.Length < 4 || source[0] != 0xFF || source[1] != 0xD8)
            {
                throw new JpegFormatException("not a JPEG");
            }

            var quantTables = new ushort[4][];
            var dcTables = new HuffmanTable?[4];
            var acTables = new HuffmanTable?[4];
            Component[]? components = null;
            int frameWidth = 0;
            int frameHeight = 0;
            int maxH = 1;
            int maxV = 1;
            int mcusPerLine = 0;
            int mcusPerColumn = 0;
            bool progressive = false;
            int restartInterval = 0;
            int adobeTransform = -1;
            bool sawFrame = false;

            int offset = 2;
            while (offset + 2 <= source.Length)
            {
                if (source[offset] != 0xFF)
                {
                    offset++;
                    continue;
                }
                byte marker = source[offset + 1];
                if (marker is 0xFF or 0x00)
                {
                    offset++; // 0xFF パディング / スタッフィングの残骸。
                    continue;
                }
                offset += 2;
                if (marker is 0xD8 or 0x01 || (marker >= 0xD0 && marker <= 0xD7))
                {
                    continue;
                }
                if (marker == 0xD9)
                {
                    break;
                }
                if (offset + 2 > source.Length)
                {
                    throw new JpegFormatException("truncated segment");
                }
                int length = (source[offset] << 8) | source[offset + 1];
                if (length < 2 || offset + length > source.Length)
                {
                    throw new JpegFormatException("bad segment length");
                }
                ReadOnlySpan<byte> payload = source.AsSpan(offset + 2, length - 2);

                switch (marker)
                {
                    case 0xDB: // DQT
                        ReadQuantTables(payload, quantTables);
                        break;

                    case 0xC4: // DHT
                        ReadHuffmanTables(payload, dcTables, acTables);
                        break;

                    case 0xDD: // DRI
                        if (payload.Length < 2)
                        {
                            throw new JpegFormatException("bad DRI");
                        }
                        restartInterval = (payload[0] << 8) | payload[1];
                        break;

                    case 0xEE: // APP14(Adobe。4 成分の色変換方式の判定に要る)
                        if (payload.Length >= 12 && payload[0] == (byte)'A' && payload[1] == (byte)'d' &&
                            payload[2] == (byte)'o' && payload[3] == (byte)'b' && payload[4] == (byte)'e')
                        {
                            adobeTransform = payload[^1];
                        }
                        break;

                    case 0xDA: // SOS
                    {
                        if (!sawFrame || components is null)
                        {
                            throw new JpegFormatException("SOS before SOF");
                        }
                        offset = DecodeScan(source, offset + length, payload, components, dcTables, acTables,
                            mcusPerLine, mcusPerColumn, progressive, restartInterval);
                        continue; // offset は既にスキャン末尾を指している。
                    }

                    default:
                        if (IsFrameMarker(marker))
                        {
                            if (sawFrame)
                            {
                                throw new JpegFormatException("multiple frames");
                            }
                            sawFrame = true;
                            progressive = marker == 0xC2;
                            ReadFrame(payload, out frameWidth, out frameHeight, out components);
                            foreach (Component c in components)
                            {
                                maxH = Math.Max(maxH, c.H);
                                maxV = Math.Max(maxV, c.V);
                            }
                            mcusPerLine = CeilDiv(frameWidth, 8 * maxH);
                            mcusPerColumn = CeilDiv(frameHeight, 8 * maxV);
                            foreach (Component c in components)
                            {
                                c.BlocksPerLine = CeilDiv(frameWidth * c.H, maxH * 8);
                                c.BlocksPerColumn = CeilDiv(frameHeight * c.V, maxV * 8);
                                c.BlocksPerLineForMcu = mcusPerLine * c.H;
                                c.BlocksPerColumnForMcu = mcusPerColumn * c.V;
                                long cells = (long)c.BlocksPerLineForMcu * c.BlocksPerColumnForMcu * 64;
                                if (cells > 512L * 1024 * 1024)
                                {
                                    throw new JpegFormatException("image too large");
                                }
                                c.Coefficients = new short[cells];
                            }
                        }
                        else if (marker is >= 0xC0 and <= 0xCF && marker is not 0xC4 and not 0xC8 and not 0xCC)
                        {
                            throw new JpegFormatException($"unsupported frame marker 0x{marker:X2}");
                        }
                        break;
                }
                offset += length;
            }

            if (!sawFrame || components is null || frameWidth <= 0 || frameHeight <= 0)
            {
                throw new JpegFormatException("no frame");
            }

            foreach (Component c in components)
            {
                ushort[]? quant = quantTables[c.QuantIndex];
                if (quant is null)
                {
                    throw new JpegFormatException("missing quantization table");
                }
                BuildSamples(c, quant);
            }
            return ToRgba(components, frameWidth, frameHeight, maxH, maxV, adobeTransform);
        }

        private static int CeilDiv(int a, int b) => (a + b - 1) / b;

        private static void ReadFrame(ReadOnlySpan<byte> payload, out int width, out int height, out Component[] components)
        {
            if (payload.Length < 6)
            {
                throw new JpegFormatException("bad SOF");
            }
            int precision = payload[0];
            if (precision != 8)
            {
                throw new JpegFormatException($"unsupported precision {precision}");
            }
            height = (payload[1] << 8) | payload[2];
            width = (payload[3] << 8) | payload[4];
            int count = payload[5];
            if (width <= 0 || height <= 0 || count is < 1 or > 4 || payload.Length < 6 + (count * 3))
            {
                throw new JpegFormatException("bad SOF geometry");
            }
            components = new Component[count];
            for (int i = 0; i < count; i++)
            {
                ReadOnlySpan<byte> entry = payload.Slice(6 + (i * 3), 3);
                int h = entry[1] >> 4;
                int v = entry[1] & 15;
                if (h is < 1 or > 4 || v is < 1 or > 4 || entry[2] > 3)
                {
                    throw new JpegFormatException("bad component spec");
                }
                components[i] = new Component { Id = entry[0], H = h, V = v, QuantIndex = entry[2] };
            }
        }

        private static void ReadQuantTables(ReadOnlySpan<byte> payload, ushort[][] tables)
        {
            int p = 0;
            while (p < payload.Length)
            {
                int precision = payload[p] >> 4;
                int index = payload[p] & 15;
                p++;
                if (index > 3 || p + (precision == 0 ? 64 : 128) > payload.Length)
                {
                    throw new JpegFormatException("bad DQT");
                }
                var table = new ushort[64];
                for (int i = 0; i < 64; i++)
                {
                    if (precision == 0)
                    {
                        table[ZigZag[i]] = payload[p++];
                    }
                    else
                    {
                        table[ZigZag[i]] = (ushort)((payload[p] << 8) | payload[p + 1]);
                        p += 2;
                    }
                }
                tables[index] = table;
            }
        }

        private static void ReadHuffmanTables(ReadOnlySpan<byte> payload, HuffmanTable?[] dc, HuffmanTable?[] ac)
        {
            Span<int> counts = stackalloc int[17];
            int p = 0;
            while (p < payload.Length)
            {
                int tableClass = payload[p] >> 4;
                int index = payload[p] & 15;
                p++;
                if (index > 3 || tableClass > 1 || p + 16 > payload.Length)
                {
                    throw new JpegFormatException("bad DHT");
                }
                int total = 0;
                for (int len = 1; len <= 16; len++)
                {
                    counts[len] = payload[p + len - 1];
                    total += counts[len];
                }
                p += 16;
                if (p + total > payload.Length)
                {
                    throw new JpegFormatException("bad DHT values");
                }
                var table = new HuffmanTable { Values = payload.Slice(p, total).ToArray() };
                p += total;

                // 正準ハフマン: 長さ順に符号語を割り当て、長さ毎の [min, max] と値配列の先頭を控える。
                int code = 0;
                int valueIndex = 0;
                for (int len = 1; len <= 16; len++)
                {
                    table.ValPtr[len] = valueIndex;
                    table.MinCode[len] = code;
                    code += counts[len];
                    valueIndex += counts[len];
                    table.MaxCode[len] = counts[len] == 0 ? -1 : code - 1;
                    code <<= 1;
                }
                if (tableClass == 0)
                {
                    dc[index] = table;
                }
                else
                {
                    ac[index] = table;
                }
            }
        }

        // ===== エントロピー符号の読み出し =====

        private sealed class BitReader
        {
            private readonly byte[] _data;
            private readonly int _end;
            private int _bitBuffer;
            private int _bitCount;

            public BitReader(byte[] data, int start, int end)
            {
                _data = data;
                Position = start;
                _end = end;
            }

            public int Position { get; private set; }

            public int ReadBit()
            {
                if (_bitCount == 0)
                {
                    if (Position >= _end)
                    {
                        return 0; // 末尾を越えたら 0 詰め(欠損データでも破綻させない)。
                    }
                    byte b = _data[Position++];
                    if (b == 0xFF)
                    {
                        byte next = Position < _end ? _data[Position] : (byte)0xD9;
                        if (next == 0x00)
                        {
                            Position++; // バイトスタッフィング。
                        }
                        else
                        {
                            Position--; // マーカは残す(スキャン終端の探索に使う)。
                            return 0;
                        }
                    }
                    _bitBuffer = b;
                    _bitCount = 8;
                }
                _bitCount--;
                return (_bitBuffer >> _bitCount) & 1;
            }

            public int Receive(int count)
            {
                int value = 0;
                for (int i = 0; i < count; i++)
                {
                    value = (value << 1) | ReadBit();
                }
                return value;
            }

            /// <summary>符号付き係数へ展開する(spec の EXTEND)。</summary>
            public int ReceiveExtend(int count)
            {
                if (count == 0)
                {
                    return 0;
                }
                int value = Receive(count);
                return value < (1 << (count - 1)) ? value - (1 << count) + 1 : value;
            }

            public int DecodeHuffman(HuffmanTable table)
            {
                int code = ReadBit();
                for (int len = 1; len <= 16; len++)
                {
                    if (table.MaxCode[len] >= 0 && code <= table.MaxCode[len])
                    {
                        int i = table.ValPtr[len] + code - table.MinCode[len];
                        if ((uint)i >= (uint)table.Values.Length)
                        {
                            throw new JpegFormatException("huffman value out of range");
                        }
                        return table.Values[i];
                    }
                    code = (code << 1) | ReadBit();
                }
                throw new JpegFormatException("bad huffman code");
            }

            /// <summary>リスタート境界: ビット位置を捨て、RSTn を読み飛ばす。</summary>
            public void SkipRestartMarker()
            {
                _bitCount = 0;
                while (Position + 1 < _end)
                {
                    if (_data[Position] == 0xFF && _data[Position + 1] >= 0xD0 && _data[Position + 1] <= 0xD7)
                    {
                        Position += 2;
                        return;
                    }
                    Position++;
                }
                Position = _end;
            }
        }

        /// <summary>SOS を復号し、スキャン終端(次のマーカ位置)を返す。</summary>
        private static int DecodeScan(byte[] source, int dataStart, ReadOnlySpan<byte> header,
            Component[] components, HuffmanTable?[] dcTables, HuffmanTable?[] acTables,
            int mcusPerLine, int mcusPerColumn, bool progressive, int restartInterval)
        {
            if (header.Length < 1)
            {
                throw new JpegFormatException("bad SOS");
            }
            int scanCount = header[0];
            if (scanCount < 1 || scanCount > components.Length || header.Length < 1 + (scanCount * 2) + 3)
            {
                throw new JpegFormatException("bad SOS components");
            }
            var scan = new Component[scanCount];
            for (int i = 0; i < scanCount; i++)
            {
                int id = header[1 + (i * 2)];
                byte tables = header[2 + (i * 2)];
                Component? found = null;
                foreach (Component c in components)
                {
                    if (c.Id == id)
                    {
                        found = c;
                        break;
                    }
                }
                scan[i] = found ?? throw new JpegFormatException("SOS references unknown component");
                scan[i].DcTable = tables >> 4;
                scan[i].AcTable = tables & 15;
                scan[i].Pred = 0;
            }
            int tail = 1 + (scanCount * 2);
            int spectralStart = header[tail];
            int spectralEnd = header[tail + 1];
            int approxHigh = header[tail + 2] >> 4;
            int approxLow = header[tail + 2] & 15;
            if (spectralStart > 63 || spectralEnd > 63 || spectralStart > spectralEnd)
            {
                throw new JpegFormatException("bad spectral selection");
            }

            var reader = new BitReader(source, dataStart, source.Length);
            int eobRun = 0;

            void DecodeBlock(Component c, int blockRow, int blockCol)
            {
                int index = ((blockRow * c.BlocksPerLineForMcu) + blockCol) * 64;
                if (index < 0 || index + 64 > c.Coefficients.Length)
                {
                    throw new JpegFormatException("block out of range");
                }
                Span<short> block = c.Coefficients.AsSpan(index, 64);
                if (!progressive)
                {
                    DecodeBaselineBlock(reader, c, block, dcTables, acTables);
                }
                else if (spectralStart == 0)
                {
                    DecodeDcProgressive(reader, c, block, dcTables, approxHigh, approxLow);
                }
                else
                {
                    DecodeAcProgressive(reader, c, block, acTables, spectralStart, spectralEnd,
                        approxHigh, approxLow, ref eobRun);
                }
            }

            // 複数成分スキャンは MCU 単位のインタリーブ、単一成分スキャンはそのコンポーネントの
            // ブロックを画像被覆ぶんだけ左上から走査する(MCU 切り上げ分は含めない)。
            bool interleaved = scanCount > 1;
            int unitCount = interleaved
                ? mcusPerLine * mcusPerColumn
                : scan[0].BlocksPerLine * scan[0].BlocksPerColumn;
            int untilRestart = restartInterval > 0 ? restartInterval : int.MaxValue;

            for (int unit = 0; unit < unitCount; unit++)
            {
                if (untilRestart == 0)
                {
                    reader.SkipRestartMarker();
                    untilRestart = restartInterval;
                    eobRun = 0;
                    foreach (Component c in scan)
                    {
                        c.Pred = 0;
                    }
                }
                untilRestart--;

                if (interleaved)
                {
                    int mcuRow = unit / mcusPerLine;
                    int mcuCol = unit % mcusPerLine;
                    foreach (Component c in scan)
                    {
                        for (int v = 0; v < c.V; v++)
                        {
                            for (int h = 0; h < c.H; h++)
                            {
                                DecodeBlock(c, (mcuRow * c.V) + v, (mcuCol * c.H) + h);
                            }
                        }
                    }
                }
                else
                {
                    Component c = scan[0];
                    DecodeBlock(c, unit / c.BlocksPerLine, unit % c.BlocksPerLine);
                }
            }

            // スキャン終端: 次の(RST 以外の)マーカまで進める。
            int p = Math.Max(reader.Position, dataStart);
            while (p + 1 < source.Length)
            {
                if (source[p] == 0xFF)
                {
                    byte m = source[p + 1];
                    if (m != 0x00 && m != 0xFF && !(m >= 0xD0 && m <= 0xD7))
                    {
                        return p;
                    }
                }
                p++;
            }
            return source.Length;
        }

        private static void DecodeBaselineBlock(BitReader reader, Component c, Span<short> block,
            HuffmanTable?[] dcTables, HuffmanTable?[] acTables)
        {
            HuffmanTable dc = dcTables[c.DcTable] ?? throw new JpegFormatException("missing DC table");
            HuffmanTable ac = acTables[c.AcTable] ?? throw new JpegFormatException("missing AC table");

            int t = reader.DecodeHuffman(dc);
            c.Pred += reader.ReceiveExtend(t);
            block[0] = (short)c.Pred;

            int k = 1;
            while (k < 64)
            {
                int rs = reader.DecodeHuffman(ac);
                int size = rs & 15;
                int run = rs >> 4;
                if (size == 0)
                {
                    if (run < 15)
                    {
                        break; // EOB
                    }
                    k += 16; // ZRL: ゼロ 16 個。
                    continue;
                }
                k += run;
                if (k > 63)
                {
                    break;
                }
                block[ZigZag[k]] = (short)reader.ReceiveExtend(size);
                k++;
            }
        }

        private static void DecodeDcProgressive(BitReader reader, Component c, Span<short> block,
            HuffmanTable?[] dcTables, int approxHigh, int approxLow)
        {
            if (approxHigh == 0)
            {
                HuffmanTable dc = dcTables[c.DcTable] ?? throw new JpegFormatException("missing DC table");
                int t = reader.DecodeHuffman(dc);
                c.Pred += reader.ReceiveExtend(t);
                block[0] = (short)(c.Pred << approxLow);
            }
            else if (reader.ReadBit() != 0)
            {
                block[0] |= (short)(1 << approxLow);
            }
        }

        private static void DecodeAcProgressive(BitReader reader, Component c, Span<short> block,
            HuffmanTable?[] acTables, int spectralStart, int spectralEnd,
            int approxHigh, int approxLow, ref int eobRun)
        {
            HuffmanTable ac = acTables[c.AcTable] ?? throw new JpegFormatException("missing AC table");

            if (approxHigh == 0)
            {
                // 第 1 パス: 係数を approxLow ぶん左シフトして置く。EOB ラン中のブロックは丸ごと空。
                if (eobRun > 0)
                {
                    eobRun--;
                    return;
                }
                int k = spectralStart;
                while (k <= spectralEnd)
                {
                    int rs = reader.DecodeHuffman(ac);
                    int size = rs & 15;
                    int run = rs >> 4;
                    if (size == 0)
                    {
                        if (run < 15)
                        {
                            eobRun = reader.Receive(run) + (1 << run) - 1;
                            break;
                        }
                        k += 16;
                        continue;
                    }
                    k += run;
                    if (k > spectralEnd)
                    {
                        break;
                    }
                    block[ZigZag[k]] = (short)(reader.ReceiveExtend(size) << approxLow);
                    k++;
                }
                return;
            }

            // 精度リファインパス: 既存の非ゼロ係数を 1 ビットずつ補正しつつ、新規係数を挿入する。
            int plus = 1 << approxLow;
            int minus = -(1 << approxLow);
            int index = spectralStart;
            if (eobRun <= 0)
            {
                while (index <= spectralEnd)
                {
                    int rs = reader.DecodeHuffman(ac);
                    int size = rs & 15;
                    int run = rs >> 4;
                    int newValue = 0;
                    if (size == 0)
                    {
                        if (run < 15)
                        {
                            // 以降このブロックを含む run 分は補正のみ(下の EOB ループが処理する)。
                            eobRun = reader.Receive(run) + (1 << run);
                            break;
                        }
                        // run == 15: ゼロ係数 16 個ぶん進む。
                    }
                    else
                    {
                        newValue = reader.ReadBit() != 0 ? plus : minus;
                    }

                    while (index <= spectralEnd)
                    {
                        int z = ZigZag[index];
                        if (block[z] != 0)
                        {
                            if (reader.ReadBit() != 0 && (block[z] & plus) == 0)
                            {
                                block[z] += (short)(block[z] >= 0 ? plus : minus);
                            }
                        }
                        else
                        {
                            if (run == 0)
                            {
                                if (newValue != 0)
                                {
                                    block[z] = (short)newValue;
                                }
                                index++;
                                break;
                            }
                            run--;
                        }
                        index++;
                    }
                }
            }
            if (eobRun > 0)
            {
                while (index <= spectralEnd)
                {
                    int z = ZigZag[index];
                    if (block[z] != 0 && reader.ReadBit() != 0 && (block[z] & plus) == 0)
                    {
                        block[z] += (short)(block[z] >= 0 ? plus : minus);
                    }
                    index++;
                }
                eobRun--;
            }
        }

        // ===== 逆量子化 + IDCT =====

        private static void BuildSamples(Component c, ushort[] quant)
        {
            int width = c.BlocksPerLineForMcu * 8;
            int height = c.BlocksPerColumnForMcu * 8;
            c.Samples = new byte[width * height];
            Span<float> coef = stackalloc float[64];
            Span<float> tmp = stackalloc float[64];

            for (int by = 0; by < c.BlocksPerColumnForMcu; by++)
            {
                for (int bx = 0; bx < c.BlocksPerLineForMcu; bx++)
                {
                    ReadOnlySpan<short> block = c.Coefficients.AsSpan((((by * c.BlocksPerLineForMcu) + bx) * 64), 64);
                    for (int i = 0; i < 64; i++)
                    {
                        coef[i] = block[i] * quant[i];
                    }
                    // 分離 IDCT: 行方向 → 列方向。import 時の 1 回きりなので素直な行列積で足りる。
                    for (int y = 0; y < 8; y++)
                    {
                        for (int x = 0; x < 8; x++)
                        {
                            float sum = 0.0f;
                            for (int u = 0; u < 8; u++)
                            {
                                sum += Basis[(u * 8) + x] * coef[(y * 8) + u];
                            }
                            tmp[(y * 8) + x] = sum;
                        }
                    }
                    int blockOrigin = (by * 8 * width) + (bx * 8);
                    for (int y = 0; y < 8; y++)
                    {
                        for (int x = 0; x < 8; x++)
                        {
                            float sum = 0.0f;
                            for (int v = 0; v < 8; v++)
                            {
                                sum += Basis[(v * 8) + y] * tmp[(v * 8) + x];
                            }
                            int value = (int)MathF.Round(sum) + 128;
                            c.Samples[blockOrigin + (y * width) + x] = (byte)Math.Clamp(value, 0, 255);
                        }
                    }
                }
            }
            c.Coefficients = []; // 以降は不要。
        }

        // ===== 色変換(最近傍アップサンプル)=====

        private static DecodedImage ToRgba(Component[] components, int width, int height, int maxH, int maxV, int adobeTransform)
        {
            int count = components.Length;
            if (count is not (1 or 3 or 4))
            {
                throw new JpegFormatException($"unsupported component count {count}");
            }
            // 3 成分は既定で YCbCr(JFIF)。Adobe transform=0 のときだけ RGB 直値。4 成分は transform=2 が YCCK。
            bool ycc = count == 3 ? adobeTransform != 0 : adobeTransform == 2;

            var pixels = new byte[width * height * 4];
            Span<int> planeWidth = stackalloc int[4];
            for (int i = 0; i < count; i++)
            {
                planeWidth[i] = components[i].BlocksPerLineForMcu * 8;
            }

            Span<byte> sample = stackalloc byte[4];
            for (int y = 0; y < height; y++)
            {
                for (int x = 0; x < width; x++)
                {
                    for (int i = 0; i < count; i++)
                    {
                        Component c = components[i];
                        sample[i] = c.Samples[((y * c.V / maxV) * planeWidth[i]) + (x * c.H / maxH)];
                    }

                    byte r, g, b;
                    if (count == 1)
                    {
                        r = g = b = sample[0];
                    }
                    else if (count == 3)
                    {
                        if (ycc)
                        {
                            YccToRgb(sample[0], sample[1], sample[2], out r, out g, out b);
                        }
                        else
                        {
                            r = sample[0];
                            g = sample[1];
                            b = sample[2];
                        }
                    }
                    else
                    {
                        byte c0 = sample[0], c1 = sample[1], c2 = sample[2];
                        if (ycc)
                        {
                            YccToRgb(c0, c1, c2, out c0, out c1, out c2);
                        }
                        // Adobe の CMYK JPEG は各成分が反転値。反転 CMY×K でそのまま RGB になる。
                        int k = sample[3];
                        r = (byte)(c0 * k / 255);
                        g = (byte)(c1 * k / 255);
                        b = (byte)(c2 * k / 255);
                    }

                    int o = ((y * width) + x) * 4;
                    pixels[o + 0] = r;
                    pixels[o + 1] = g;
                    pixels[o + 2] = b;
                    pixels[o + 3] = 255; // JPEG にアルファは無い。
                }
            }
            return new DecodedImage { Width = width, Height = height, Pixels = pixels };
        }

        private static void YccToRgb(byte y, byte cb, byte cr, out byte r, out byte g, out byte b)
        {
            float fy = y;
            float fcb = cb - 128.0f;
            float fcr = cr - 128.0f;
            r = ClampByte(fy + (1.402f * fcr));
            g = ClampByte(fy - (0.344136f * fcb) - (0.714136f * fcr));
            b = ClampByte(fy + (1.772f * fcb));
        }

        private static byte ClampByte(float value) => (byte)Math.Clamp((int)MathF.Round(value), 0, 255);
    }
}
