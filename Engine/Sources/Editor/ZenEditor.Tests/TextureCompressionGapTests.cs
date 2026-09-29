using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using Xunit;
using ZenEditor.Core.Assets;

namespace ZenEditor.Tests
{
    /// <summary>
    /// テクスチャ圧縮(Zen-TextureCookHost.dll = C++ texcook。CLI 検証は Zen-TextureCooker.exe 経由)の契約テスト。
    /// 2026-09-12 の穴出し(設定の結線漏れ / BC4 不在 / アルファ判定が二値)を期待する契約の形で先に書いた赤テストで、
    /// 2026-09-21 に実装が入って緑になった(quality / maxsize / grayscale→BC4 / カットアウト→BC1 の 1bit アルファ)。
    /// <para>
    /// product blob のレイアウト(C++ <c>TextureProduct</c> と一致。payload +16 が root):
    /// width +0 / height +4 / mipCount +8 / format +12 / srgb +16 / pixelChunk +20 / addressMode +24。
    /// format の値は <c>TextureProductFormat</c>(0=Rgba8 / 1=Bc7 / 2=Bc1 / 3=Bc3 / 4=Bc5 / 5=Rgba16F / 6=Bc6H)。
    /// </para>
    /// </summary>
    public sealed class TextureCompressionGapTests : IDisposable
    {
        private const int FormatRgba8 = 0;
        private const int FormatBc7 = 1;
        private const int FormatBc1 = 2;
        private const int FormatBc3 = 3;
        private const int FormatBc5 = 4;

        /// <summary>単チャンネル(AO/Roughness/高さ/マスク)用の BC4(C++ <c>TextureProductFormat::Bc4Unorm</c>)。</summary>
        private const int FormatBc4 = 7;

        private readonly List<string> _temp = new();

        // ---- 設定の結線漏れ: 詳細パネルにあるのに CLI へ渡っていない ----------------------------------

        /// <summary>
        /// Compression Quality(TextureAsset.CompressionQuality)は詳細パネルに露出しているのに
        /// cook 入力値(TextureCookRequest)へ導出されていない。bc7e / ispc_texcomp はどちらも品質段階を持つので、値として届ける。
        /// </summary>
        [Fact]
        public void BuildRequest_PassesCompressionQuality()
        {
            TextureCookRequest request = BuildRequest(asset =>
            {
                asset.Compression = TextureCompression.HDR; // BC7 経路(品質段階が効くコーデック)
                asset.CompressionQuality = 0.25;
            });

            // 導出 record(TextureCookRequest)に CompressionQuality が載っていない = cook へ届かない。
            System.Reflection.PropertyInfo? property = request.GetType().GetProperty("CompressionQuality");
            Assert.True(property != null, "TextureCookRequest が CompressionQuality を持たない(CompressionQuality が cook へ届かない)");
            Assert.Equal(0.25f, (float)property!.GetValue(request)!, 3);
        }

        /// <summary>
        /// Max Texture Size(TextureAsset.MaxTextureSize)も同様に渡っていない。
        /// 0 = 無制限、それ以外は「長辺をこの値以下へ縮めてから焼く」= VRAM 予算をアセット側で絞る唯一の手段。
        /// </summary>
        [Fact]
        public void BuildRequest_PassesMaxTextureSize()
        {
            TextureCookRequest request = BuildRequest(asset => asset.MaxTextureSize = 512);

            System.Reflection.PropertyInfo? property = request.GetType().GetProperty("MaxTextureSize");
            Assert.True(property != null, "TextureCookRequest が MaxTextureSize を持たない(MaxTextureSize が cook へ届かない)");
            Assert.Equal(512, (int)property!.GetValue(request)!);
        }

        /// <summary>
        /// MaxTextureSize = 0(既定)は無制限。導出 record に載るなら 0 のまま透過する(native 側で「制限なし」)。
        /// </summary>
        [Fact]
        public void BuildRequest_KeepsMaxTextureSizeZeroWhenUnlimited()
        {
            TextureCookRequest request = BuildRequest(asset => asset.MaxTextureSize = 0);

            System.Reflection.PropertyInfo? property = request.GetType().GetProperty("MaxTextureSize");
            if (property == null)
            {
                return;
            }
            Assert.Equal(0, (int)property.GetValue(request)!);
        }

        // ---- texcook 本体: フォーマット選択 ------------------------------------------------------------

        /// <summary>
        /// 単チャンネル役割(高さ/AO/Roughness 単体/マスク)が無く、PackedMask 経由で 4ch へ膨らむ。
        /// RHI には Bc4R_Unorm が既にあるので、product 側の形式と --compression grayscale を足せば通る。
        /// </summary>
        [Fact]
        public void Cook_GrayscaleCompression_ProducesBc4()
        {
            string? exe = FindTool();
            if (exe == null)
            {
                return;
            }

            string src = WriteSource(8, 8, (x, y) => ((byte)(x * 32), (byte)(x * 32), (byte)(x * 32), (byte)255));
            string cooked = TempPath("cooked");
            Assert.Equal(0, RunTool(exe, "--in", src, "--out", cooked,
                "--compression", "grayscale", "--srgb", "0", "--width", "8", "--height", "8"));
            Assert.Equal(FormatBc4, ReadProductFormat(cooked));
        }

        /// <summary>
        /// アルファ判定が「A != 255 が 1 つでもあれば BC3」の二値(texcook の HasAlpha)。
        /// 0/255 だけのカットアウトマスクは BC1 の 1bit アルファで足り、BC3 はサイズが倍になる。
        /// </summary>
        [Fact]
        public void Cook_BinaryAlpha_UsesBc1NotBc3()
        {
            string? exe = FindTool();
            if (exe == null)
            {
                return;
            }

            // 市松のカットアウト(alpha は 0 か 255 のみ)。
            string src = WriteSource(8, 8, (x, y) => (200, 100, 50, (byte)(((x + y) % 2 == 0) ? 255 : 0)));
            string cooked = TempPath("cooked");
            Assert.Equal(0, RunTool(exe, "--in", src, "--out", cooked,
                "--compression", "basecolor", "--srgb", "1", "--width", "8", "--height", "8"));
            Assert.Equal(FormatBc1, ReadProductFormat(cooked));
        }

        /// <summary>
        /// 形式が BC1 なだけでは足りない: 透明テクセルが**実際に透明として符号化されている**こと。
        /// BC1 の 1bit アルファ = 3 色モード(color0 &lt;= color1)で index 3。市松なので全ブロックで (x+y) 奇数が index 3。
        /// </summary>
        [Fact]
        public void Cook_BinaryAlpha_EncodesTransparentTexelsAsPunchThrough()
        {
            string? exe = FindTool();
            if (exe == null)
            {
                return;
            }

            string src = WriteSource(8, 8, (x, y) => (200, 100, 50, (byte)(((x + y) % 2 == 0) ? 255 : 0)));
            string cooked = TempPath("cooked");
            Assert.Equal(0, RunTool(exe, "--in", src, "--out", cooked,
                "--compression", "basecolor", "--srgb", "1", "--width", "8", "--height", "8", "--mipgen", "none"));
            Assert.Equal(FormatBc1, ReadProductFormat(cooked));

            byte[] blocks = ReadPixelBulk(cooked);
            Assert.Equal(2 * 2 * 8, blocks.Length); // 8x8 = 2x2 ブロック × 8B
            for (int block = 0; block < 4; block++)
            {
                int offset = block * 8;
                int color0 = blocks[offset] | (blocks[offset + 1] << 8);
                int color1 = blocks[offset + 2] | (blocks[offset + 3] << 8);
                Assert.True(color0 <= color1, "透明を持つブロックは 3 色モード(color0 <= color1)");
                uint indices = BitConverter.ToUInt32(blocks, offset + 4);
                for (int i = 0; i < 16; i++)
                {
                    int x = i % 4;
                    int y = i / 4;
                    bool transparent = (x + y) % 2 != 0; // ブロック原点は 4 の倍数なので市松の位相はブロック内座標と同じ
                    uint index = (indices >> (i * 2)) & 3u;
                    Assert.Equal(transparent, index == 3u);
                }
            }
        }

        /// <summary>PackedMask の A はデータ。0/255 だけでも 1bit アルファにしない(BC1 の透明テクセルは RGB が 0 で読める)。</summary>
        [Fact]
        public void Cook_PackedMaskBinaryAlpha_StaysBc3()
        {
            string? exe = FindTool();
            if (exe == null)
            {
                return;
            }

            string src = WriteSource(8, 8, (x, y) => (200, 100, 50, (byte)(((x + y) % 2 == 0) ? 255 : 0)));
            string cooked = TempPath("cooked");
            Assert.Equal(0, RunTool(exe, "--in", src, "--out", cooked,
                "--compression", "packedmask", "--srgb", "0", "--width", "8", "--height", "8"));
            Assert.Equal(FormatBc3, ReadProductFormat(cooked));
        }

        /// <summary>中間アルファがあるときは BC3。</summary>
        [Fact]
        public void Cook_GradientAlpha_UsesBc3()
        {
            string? exe = FindTool();
            if (exe == null)
            {
                return;
            }

            string src = WriteSource(8, 8, (x, y) => (200, 100, 50, (byte)(x * 30)));
            string cooked = TempPath("cooked");
            Assert.Equal(0, RunTool(exe, "--in", src, "--out", cooked,
                "--compression", "basecolor", "--srgb", "1", "--width", "8", "--height", "8"));
            Assert.Equal(FormatBc3, ReadProductFormat(cooked));
        }

        // ---- texcook 本体: 設定が出力に効く --------------------------------------------------------------

        /// <summary>--maxsize は焼く前のダウンスケール。product の寸法が縮み、mip 数もそれに追従する。</summary>
        [Fact]
        public void Cook_MaxSize_DownscalesBeforeEncoding()
        {
            string? exe = FindTool();
            if (exe == null)
            {
                return;
            }

            string src = WriteSource(32, 32, (x, y) => ((byte)(x * 8), (byte)(y * 8), 0, 255));
            string cooked = TempPath("cooked");
            Assert.Equal(0, RunTool(exe, "--in", src, "--out", cooked,
                "--compression", "basecolor", "--srgb", "1", "--width", "32", "--height", "32",
                "--maxsize", "8"));

            Assert.Equal(8u, ReadProductField(cooked, 0));  // width
            Assert.Equal(8u, ReadProductField(cooked, 4));  // height
            Assert.Equal(4u, ReadProductField(cooked, 8));  // mipCount: 8→4→2→1
        }

        /// <summary>
        /// --quality は BC7 の符号化強度。0 と 1 で出力ブロックが変わる(= 値が本当に効いている)。
        /// 現状は既定固定なので、そもそもオプションが未知で落ちる。
        /// </summary>
        [Fact]
        public void Cook_Quality_ChangesEncodedBytes()
        {
            string? exe = FindTool();
            if (exe == null)
            {
                return;
            }

            // 平坦だとどの品質でも同じブロックに落ちるのでノイズを入れる。
            string src = WriteSource(16, 16, (x, y) =>
            {
                int n = (x * 37 + y * 101) & 0xFF;
                return ((byte)n, (byte)(255 - n), (byte)(n * 3), (byte)255);
            });
            string low = TempPath("low");
            string high = TempPath("high");
            Assert.Equal(0, RunTool(exe, "--in", src, "--out", low, "--compression", "hdr",
                "--srgb", "0", "--width", "16", "--height", "16", "--quality", "0"));
            Assert.Equal(0, RunTool(exe, "--in", src, "--out", high, "--compression", "hdr",
                "--srgb", "0", "--width", "16", "--height", "16", "--quality", "1"));

            Assert.Equal(FormatBc7, ReadProductFormat(low));
            Assert.Equal(FormatBc7, ReadProductFormat(high));
            Assert.NotEqual(ReadPixelBulk(low), ReadPixelBulk(high));
        }

        // ---- ヘルパ ------------------------------------------------------------------------------------

        /// <summary>アセットを構成して cook 入力値(<see cref="TextureCookRequest"/>)へ導出する。純関数なのでツール不要。</summary>
        private static TextureCookRequest BuildRequest(Action<Texture2DAsset> configure)
        {
            var asset = new Texture2DAsset
            {
                SourceData = new TextureSourceData
                {
                    Width = 8,
                    Height = 8,
                    Format = ZenEditor.Image.TextureSourceFormat.RGBA8,
                    Pixels = new AssetBulkData(new byte[8 * 8 * 4]),
                },
            };
            configure(asset);
            return TextureCookRequest.From(asset);
        }

        private static AssetTypeRegistry NewRegistry()
        {
            var types = new AssetTypeRegistry();
            types.RegisterType(new AssetTypeDescriptor { Type = typeof(Texture2DAsset), DisplayName = "Texture" });
            return types;
        }

        /// <summary>RGBA8 の source .znasset を書いて絶対パスを返す。</summary>
        private string WriteSource(int width, int height, Func<int, int, (byte R, byte G, byte B, byte A)> shade)
        {
            byte[] pixels = new byte[width * height * 4];
            for (int y = 0; y < height; y++)
            {
                for (int x = 0; x < width; x++)
                {
                    (byte r, byte g, byte b, byte a) = shade(x, y);
                    int i = (y * width + x) * 4;
                    pixels[i + 0] = r;
                    pixels[i + 1] = g;
                    pixels[i + 2] = b;
                    pixels[i + 3] = a;
                }
            }

            var asset = new Texture2DAsset
            {
                SourceData = new TextureSourceData
                {
                    Width = width,
                    Height = height,
                    Format = ZenEditor.Image.TextureSourceFormat.RGBA8,
                    Pixels = new AssetBulkData(pixels),
                },
            };
            string path = TempPath("src");
            File.WriteAllBytes(path, new AssetSerializer(NewRegistry()).Write(asset, AssetId.New(), editorMetadata: null));
            return path;
        }

        private static uint ReadProductField(string cookedPath, int offsetInRoot)
        {
            Assert.True(AssetFile.TryReadHeader(cookedPath, out AssetFileHeader header));
            byte[] payload = AssetFile.ReadPayload(cookedPath, header);
            Assert.Equal(0x42525A50u, BitConverter.ToUInt32(payload, 0)); // 'ZPRB'
            return BitConverter.ToUInt32(payload, 16 + offsetInRoot);
        }

        private static int ReadProductFormat(string cookedPath) => (int)ReadProductField(cookedPath, 12);

        private static byte[] ReadPixelBulk(string cookedPath)
        {
            // テクスチャ product のピクセルは mip ごとのチャンク(CAS)。全 mip を mip 0 から連結して返す(旧規約の 1 チャンクと同じ並び)。
            Assert.True(AssetFile.TryReadHeader(cookedPath, out AssetFileHeader header));
            Assert.NotEmpty(header.BulkChunks);
            using var pixels = new MemoryStream();
            foreach (BulkChunkRef chunk in header.BulkChunks)
            {
                pixels.Write(AssetFile.ReadBulkChunk(cookedPath, chunk));
            }
            return pixels.ToArray();
        }

        private string TempPath(string tag)
        {
            string path = Path.Combine(Path.GetTempPath(), $"ZenTexGap_{tag}_{Guid.NewGuid():N}.znasset");
            _temp.Add(path);
            return path;
        }

        private static int RunTool(string exe, params string[] args)
        {
            var psi = new ProcessStartInfo(exe) { UseShellExecute = false, CreateNoWindow = true };
            foreach (string a in args) { psi.ArgumentList.Add(a); }
            using Process? p = Process.Start(psi);
            Assert.NotNull(p);
            Assert.True(p!.WaitForExit(60_000), "texcook did not exit in time");
            return p.ExitCode;
        }

        // EngineTools と同じ探索(binaries/tools 上方向)。TextureCookToolTests と同じ規約。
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
