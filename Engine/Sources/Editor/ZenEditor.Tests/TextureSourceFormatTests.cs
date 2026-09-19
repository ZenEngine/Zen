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
    /// import が<b>元ファイルの深度とチャンネル数を保つ</b>ことの検証(2026-09-12)。
    /// 以前は何を入れても RGBA8 へ正規化していたため、16bit ハイトマップや HDR が取り込みの時点で
    /// 失われ、cook 側に BC4/BC6H を足しても届かなかった。8bit 4ch へ潰すのは cook の符号化時点。
    /// </summary>
    public sealed class TextureSourceFormatTests : IDisposable
    {
        private readonly List<string> _temp = new();

        // ---- PNG: 深度とチャンネル数の保持 --------------------------------------------------------

        [Fact]
        public void Png_Gray8_StaysSingleChannel()
        {
            byte[] png = MakePng(4, 4, bitDepth: 8, colorType: 0, (x, y) => new[] { (byte)(x * 16 + y) });

            Assert.True(PngDecoder.TryDecode(png, out DecodedImage? image));
            Assert.NotNull(image);
            Assert.Equal(TextureSourceFormat.G8, image!.Format);
            Assert.Equal(4 * 4, image.Pixels.Length);
            Assert.Equal(16 + 1, image.Pixels[1 * 4 + 1]); // (x=1,y=1)
        }

        [Fact]
        public void Png_Gray16_KeepsLowByte()
        {
            // 16bit の下位バイトまで保持されること(以前は上位バイトだけ採って切り捨てていた)。
            byte[] png = MakePng(2, 2, bitDepth: 16, colorType: 0,
                (x, y) => new byte[] { 0x12, 0x34 }); // ビッグエンディアン 0x1234

            Assert.True(PngDecoder.TryDecode(png, out DecodedImage? image));
            Assert.Equal(TextureSourceFormat.G16, image!.Format);
            Assert.Equal(2 * 2 * 2, image.Pixels.Length);
            Assert.Equal(0x34, image.Pixels[0]); // リトルエンディアンで格納
            Assert.Equal(0x12, image.Pixels[1]);
        }

        [Fact]
        public void Png_Rgba16_KeepsAllChannels()
        {
            byte[] png = MakePng(2, 2, bitDepth: 16, colorType: 6,
                (x, y) => new byte[] { 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88 });

            Assert.True(PngDecoder.TryDecode(png, out DecodedImage? image));
            Assert.Equal(TextureSourceFormat.RGBA16, image!.Format);
            Assert.Equal(2 * 2 * 8, image.Pixels.Length);
            Assert.Equal(new byte[] { 0x22, 0x11, 0x44, 0x33, 0x66, 0x55, 0x88, 0x77 }, image.Pixels[..8]);
        }

        [Fact]
        public void Png_Rgb8_StaysRgba8()
        {
            byte[] png = MakePng(2, 2, bitDepth: 8, colorType: 2, (x, y) => new byte[] { 10, 20, 30 });

            Assert.True(PngDecoder.TryDecode(png, out DecodedImage? image));
            Assert.Equal(TextureSourceFormat.RGBA8, image!.Format);
            Assert.Equal(new byte[] { 10, 20, 30, 255 }, image.Pixels[..4]);
        }

        // ---- TGA: グレースケール ------------------------------------------------------------------

        [Fact]
        public void Tga_Gray8_StaysSingleChannel()
        {
            byte[] tga = new byte[18 + 4 * 4];
            tga[2] = 3;   // grayscale
            tga[12] = 4;  // width
            tga[14] = 4;  // height
            tga[16] = 8;  // depth
            tga[17] = 0x20; // 上原点(反転なし)
            for (int i = 0; i < 16; i++)
            {
                tga[18 + i] = (byte)(i * 8);
            }

            Assert.True(TgaDecoder.TryDecode(tga, out DecodedImage? image));
            Assert.Equal(TextureSourceFormat.G8, image!.Format);
            Assert.Equal(16, image.Pixels.Length);
            Assert.Equal(8 * 5, image.Pixels[5]);
        }

        // ---- import → cook 引数 -------------------------------------------------------------------

        /// <summary>
        /// .hdr/.exr を名乗るインポータは 1 つだけ(2 つあると登録順で勝敗が変わる)。
        /// 2D として取り込むかどうかは <see cref="HdrImportOptions"/> で選ぶ。
        /// </summary>
        [Fact]
        public void HdrExtensions_HaveExactlyOneImporter()
        {
            Assert.False(new TextureImporter().CanImport(".hdr"));
            Assert.False(new TextureImporter().CanImport(".exr"));
            Assert.True(new TextureCubeImporter().CanImport(".hdr"));
            Assert.True(new TextureCubeImporter().CanImport(".exr"));

            var options = Assert.IsType<HdrImportOptions>(new TextureCubeImporter().CreateDefaultOptions());
            Assert.Equal(HdrImportTarget.Cubemap, options.ImportAs); // 既定は従来どおりキューブ
        }

        [Fact]
        public void Import_Png16_PreservesFormatIntoSourceData()
        {
            string path = TempPath(".png");
            File.WriteAllBytes(path, MakePng(2, 2, bitDepth: 16, colorType: 0, (x, y) => new byte[] { 0xAB, 0xCD }));

            AssetImportResult result = new TextureImporter().Import(new AssetImportContext { SourcePath = path });

            Assert.True(result.Success);
            var texture = Assert.IsType<Texture2DAsset>(Assert.Single(result.Assets));
            Assert.Equal(TextureSourceFormat.G16, texture.SourceData!.Format);
            Assert.Equal(2 * 2 * 2, texture.SourceData.Pixels!.Load().Length);
        }

        [Fact]
        public void BuildRequest_PassesSourceFormat()
        {
            var asset = new Texture2DAsset
            {
                SourceData = new TextureSourceData
                {
                    Width = 4,
                    Height = 4,
                    Format = TextureSourceFormat.G16,
                    Pixels = new AssetBulkData(new byte[4 * 4 * 2]),
                },
            };

            // cook 入力値の導出(純関数)。native(DLL)はこの値をそのまま受け取る = ソース形式が cook へ届く。
            TextureCookRequest request = TextureCookRequest.From(asset);
            Assert.Equal(TextureSourceFormat.G16, request.SourceFormat);
            Assert.Equal(4, request.Width);
            Assert.Equal(4, request.Height);
        }

        // ---- cook: ソース形式を受けて焼く(要 Zen-TextureCooker 再ビルド) -------------------------

        /// <summary>16bit グレースケールのソースを受け取れる(LDR コーデックへは RGBA8 へ正規化してから渡す)。</summary>
        [Fact]
        public void Cook_G16Source_EncodesWithoutError()
        {
            string? exe = FindTool();
            if (exe == null)
            {
                return;
            }

            byte[] pixels = new byte[8 * 8 * 2];
            for (int i = 0; i < 8 * 8; i++)
            {
                pixels[i * 2] = (byte)(i * 3);       // 下位
                pixels[i * 2 + 1] = (byte)(i * 2);   // 上位
            }
            string src = WriteSource(8, 8, TextureSourceFormat.G16, pixels);
            string cooked = TempPath(".znasset");

            Assert.Equal(0, RunTool(exe, "--in", src, "--out", cooked, "--compression", "packedmask",
                "--srgb", "0", "--width", "8", "--height", "8", "--srcformat", "g16"));
            Assert.Equal(2, ReadProductFormat(cooked)); // BC1(グレー = 不透明)
        }

        /// <summary>float ソース + 役割 HDR は BC6H(product format = 6)。8bit を経由しない。</summary>
        [Fact]
        public void Cook_FloatSourceWithHdrRole_ProducesBc6H()
        {
            string? exe = FindTool();
            if (exe == null)
            {
                return;
            }

            byte[] pixels = new byte[8 * 8 * 16];
            for (int i = 0; i < 8 * 8; i++)
            {
                // 1.0 を超える値(HDR)。8bit へ落とすと潰れる領域。
                BitConverter.GetBytes(4.0f + i).CopyTo(pixels, i * 16);
                BitConverter.GetBytes(2.0f).CopyTo(pixels, i * 16 + 4);
                BitConverter.GetBytes(0.5f).CopyTo(pixels, i * 16 + 8);
                BitConverter.GetBytes(1.0f).CopyTo(pixels, i * 16 + 12);
            }
            string src = WriteSource(8, 8, TextureSourceFormat.RGBA32F, pixels);
            string cooked = TempPath(".znasset");

            Assert.Equal(0, RunTool(exe, "--in", src, "--out", cooked, "--compression", "hdr",
                "--srgb", "0", "--width", "8", "--height", "8", "--srcformat", "rgba32f"));
            Assert.Equal(6, ReadProductFormat(cooked)); // TextureProductFormat::Bc6HUfloat
            Assert.Equal(0u, ReadProductField(cooked, 16) & 0xFFu); // srgb = false
        }

        // ---- 表示用の畳み込み ---------------------------------------------------------------------

        [Fact]
        public void ToRgba8_G16_TakesHighByte()
        {
            byte[] source = { 0x34, 0x12 }; // リトルエンディアン 0x1234
            byte[] rgba = ImageConvert.ToRgba8(source, 1, 1, TextureSourceFormat.G16);
            Assert.Equal(new byte[] { 0x12, 0x12, 0x12, 255 }, rgba);
        }

        [Fact]
        public void ToRgba8_Float_ClampsAndEncodesSrgb()
        {
            // リニア 1.0 は sRGB でも 255、0.0 は 0。範囲外(2.0 / -1.0)はクランプ。
            byte[] source = new byte[16];
            BitConverter.GetBytes(2.0f).CopyTo(source, 0);
            BitConverter.GetBytes(0.0f).CopyTo(source, 4);
            BitConverter.GetBytes(-1.0f).CopyTo(source, 8);
            BitConverter.GetBytes(1.0f).CopyTo(source, 12);

            byte[] rgba = ImageConvert.ToRgba8(source, 1, 1, TextureSourceFormat.RGBA32F);

            Assert.Equal(255, rgba[0]);
            Assert.Equal(0, rgba[1]);
            Assert.Equal(0, rgba[2]);
            Assert.Equal(255, rgba[3]); // アルファは転送関数を通さない
        }

        [Fact]
        public void Thumbnail_IsBuiltFromNonRgba8Source()
        {
            var texture = new Texture2DAsset
            {
                SourceData = new TextureSourceData
                {
                    Width = 4,
                    Height = 4,
                    Format = TextureSourceFormat.G8,
                    Pixels = new AssetBulkData(new byte[4 * 4]),
                },
            };

            // 以前は「RGBA8 として長さが足りない」と判断して null を返していた。
            Assert.NotNull(texture.BuildThumbnail());
        }

        // ---- ヘルパ --------------------------------------------------------------------------------

        /// <summary>最小の PNG を組む(フィルタ 0・単一 IDAT)。shade は 1 ピクセルぶんのサンプル列を返す。</summary>
        private static byte[] MakePng(int width, int height, int bitDepth, int colorType,
            Func<int, int, byte[]> shade)
        {
            int channels = colorType switch { 0 => 1, 2 => 3, 4 => 2, _ => 4 };
            int bytesPerPixel = channels * (bitDepth / 8);
            var raw = new List<byte>();
            for (int y = 0; y < height; y++)
            {
                raw.Add(0); // フィルタ None
                for (int x = 0; x < width; x++)
                {
                    byte[] sample = shade(x, y);
                    Assert.Equal(bytesPerPixel, sample.Length);
                    raw.AddRange(sample);
                }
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
            ihdr.AddRange(new byte[] { 0, 0, 0 }); // compression / filter / interlace
            png.AddRange(Chunk("IHDR", ihdr.ToArray()));
            png.AddRange(Chunk("IDAT", deflated.ToArray()));
            png.AddRange(Chunk("IEND", Array.Empty<byte>()));
            return png.ToArray();
        }

        // CRC はデコーダが検証しないのでゼロで埋める(この土俵での最小構成)。
        private static byte[] Chunk(string type, byte[] data)
        {
            var chunk = new List<byte>();
            chunk.AddRange(BigEndian(data.Length));
            foreach (char c in type) { chunk.Add((byte)c); }
            chunk.AddRange(data);
            chunk.AddRange(new byte[4]);
            return chunk.ToArray();
        }

        private static byte[] BigEndian(int value) =>
            new[] { (byte)(value >> 24), (byte)(value >> 16), (byte)(value >> 8), (byte)value };

        /// <summary>指定形式のソース .znasset を書いて絶対パスを返す。</summary>
        private string WriteSource(int width, int height, TextureSourceFormat format, byte[] pixels)
        {
            var types = new AssetTypeRegistry();
            types.RegisterType(new AssetTypeDescriptor { Type = typeof(Texture2DAsset), DisplayName = "Texture" });
            var asset = new Texture2DAsset
            {
                SourceData = new TextureSourceData
                {
                    Width = width,
                    Height = height,
                    Format = format,
                    Pixels = new AssetBulkData(pixels),
                },
            };
            string path = TempPath(".znasset");
            File.WriteAllBytes(path, new AssetSerializer(types).Write(asset, AssetId.New(), editorMetadata: null));
            return path;
        }

        // product blob('ZPRB' 16B + TextureProduct root)。format は root +12。
        private static uint ReadProductField(string cookedPath, int offsetInRoot)
        {
            Assert.True(AssetFile.TryReadHeader(cookedPath, out AssetFileHeader header));
            byte[] payload = AssetFile.ReadPayload(cookedPath, header);
            Assert.Equal(0x42525A50u, BitConverter.ToUInt32(payload, 0)); // 'ZPRB'
            return BitConverter.ToUInt32(payload, 16 + offsetInRoot);
        }

        private static int ReadProductFormat(string cookedPath) => (int)ReadProductField(cookedPath, 12);

        private static int RunTool(string exe, params string[] args)
        {
            var psi = new System.Diagnostics.ProcessStartInfo(exe) { UseShellExecute = false, CreateNoWindow = true };
            foreach (string a in args) { psi.ArgumentList.Add(a); }
            using System.Diagnostics.Process? p = System.Diagnostics.Process.Start(psi);
            Assert.NotNull(p);
            Assert.True(p!.WaitForExit(60_000), "texcook did not exit in time");
            return p.ExitCode;
        }

        private string TempPath(string extension)
        {
            string path = Path.Combine(Path.GetTempPath(), $"ZenTexSrc_{Guid.NewGuid():N}{extension}");
            _temp.Add(path);
            return path;
        }

        private static string? FindTool()
        {
            const string fileName = "Zen-TextureCooker.exe";
            string? env = Environment.GetEnvironmentVariable("ZEN_ENGINE_TOOLS_DIR");
            if (!string.IsNullOrEmpty(env) && File.Exists(Path.Combine(env, fileName)))
            {
                return Path.Combine(env, fileName);
            }
            for (DirectoryInfo? dir = new(AppContext.BaseDirectory); dir != null; dir = dir.Parent)
            {
                string candidate = Path.Combine(dir.FullName, "binaries", "tools", fileName);
                if (File.Exists(candidate)) { return candidate; }
            }
            return null;
        }

        public void Dispose()
        {
            foreach (string path in _temp)
            {
                try { File.Delete(path); } catch { }
            }
        }
    }
}
