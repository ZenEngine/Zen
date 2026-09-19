using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Threading.Tasks;
using Xunit;
using ZenEditor.Core.Assets;
using ZenEditor.Image;

namespace ZenEditor.Tests
{
    /// <summary>
    /// Texture2D cook の in-proc 化(Zen-TextureCookHost.dll を <see cref="TextureCooker"/> が P/Invoke)の検証。
    /// (a) in-proc の産物が CLI(Zen-TextureCooker.exe = 同 DLL の薄皮)の産物とバイト一致する
    ///     = C# 側の値導出(TextureCookRequest)と CLI 引数の意味づけが同じ。
    /// (b) エンコーダのスレッド分割数を変えても産物がバイト一致する(ブロック単位の決定的エンコード)。
    /// (c) 複数テクスチャを並列に in-proc cook できる(DLL の再入可能契約)。
    /// DLL/exe 未ビルド環境では skip 相当で通す(dev 統合チェック)。
    /// </summary>
    public sealed class TextureCookHostTests : IDisposable
    {
        private readonly List<string> _temp = new();

        [Fact]
        public void InProcessCook_MatchesCliProduct_ByteForByte()
        {
            string? exe = FindTool("Zen-TextureCooker.exe");
            if (exe == null || FindTool("Zen-TextureCookHost.dll") == null)
            {
                return;
            }

            var types = NewRegistry();
            // 256x256 RGBA8・アルファ勾配(BC3 経路)・mip 付き。blocksY=64 なので行並列が実際に効く寸法。
            (string src, AssetId id) = WriteSource(types, 256, 256, asset =>
            {
                asset.Compression = TextureCompression.BaseColor;
                asset.AddressMode = TextureAddress.Clamp;
            }, (x, y) => ((byte)x, (byte)y, (byte)(x ^ y), (byte)(x * 255 / 255)));

            string inProc = TempPath("inproc");
            AssetCookResult result = new TextureCooker(types).Cook(new AssetCookContext
            {
                AssetFilePath = src,
                OutputPath = inProc,
            });
            Assert.True(result.Success, string.Join("; ", result.Errors));

            string cli = TempPath("cli");
            Assert.Equal(0, RunTool(exe, "--in", src, "--out", cli, "--compression", "basecolor", "--srgb", "1",
                "--address", "clamp", "--mipgen", "average", "--srcformat", "rgba8",
                "--width", "256", "--height", "256", "--threads", "1"));

            byte[] a = File.ReadAllBytes(inProc);
            byte[] b = File.ReadAllBytes(cli);
            Assert.Equal(b, a);

            Assert.True(AssetFile.TryReadHeader(inProc, out AssetFileHeader header));
            Assert.Equal(id, header.AssetId);              // guid 引き継ぎ
            Assert.Equal(AssetTypeId.Hash("Zen.Texture2D"), header.AssetTypeId); // 'TEX2'
            byte[] payload = AssetFile.ReadPayload(inProc, header);
            Assert.Equal(3u, BitConverter.ToUInt32(payload, 16 + 12)); // format = Bc3(アルファ勾配)
            Assert.Equal(9u, BitConverter.ToUInt32(payload, 16 + 8));  // mipCount: 256 → 1 = 9 段
        }

        [Fact]
        public void Cli_ThreadCountDoesNotChangeProduct()
        {
            string? exe = FindTool("Zen-TextureCooker.exe");
            if (exe == null)
            {
                return;
            }

            var types = NewRegistry();
            // HDR 役割の 8bit ソース = BC7(bc7e)経路。BC1/3(ispc_texcomp)は上のテストが担う。
            (string src, _) = WriteSource(types, 128, 128, asset => asset.Compression = TextureCompression.HDR,
                (x, y) => ((byte)(x * 2), (byte)(y * 2), (byte)((x + y) & 0xFF), (byte)255));

            string one = TempPath("t1");
            string many = TempPath("t8");
            Assert.Equal(0, RunTool(exe, "--in", src, "--out", one, "--compression", "hdr", "--srgb", "0",
                "--width", "128", "--height", "128", "--threads", "1"));
            Assert.Equal(0, RunTool(exe, "--in", src, "--out", many, "--compression", "hdr", "--srgb", "0",
                "--width", "128", "--height", "128", "--threads", "8"));
            Assert.Equal(File.ReadAllBytes(one), File.ReadAllBytes(many));
        }

        [Fact]
        public void InProcessCook_IsReentrant_AcrossParallelTextures()
        {
            if (FindTool("Zen-TextureCookHost.dll") == null)
            {
                return;
            }

            var types = NewRegistry();
            const int count = 8;
            var sources = new (string Src, AssetId Id, string Out)[count];
            for (int i = 0; i < count; i++)
            {
                int seed = i;
                (string src, AssetId id) = WriteSource(types, 64, 64,
                    asset => asset.Compression = seed % 2 == 0 ? TextureCompression.PackedMask : TextureCompression.NormalMap,
                    (x, y) => ((byte)(x + seed), (byte)(y * 3), (byte)seed, (byte)255));
                sources[i] = (src, id, TempPath($"par{i}"));
            }

            var cooker = new TextureCooker(types);
            var results = new AssetCookResult[count];
            Parallel.For(0, count, i =>
            {
                results[i] = cooker.Cook(new AssetCookContext { AssetFilePath = sources[i].Src, OutputPath = sources[i].Out });
            });

            for (int i = 0; i < count; i++)
            {
                Assert.True(results[i].Success, string.Join("; ", results[i].Errors));
                Assert.True(AssetFile.TryReadHeader(sources[i].Out, out AssetFileHeader header));
                Assert.Equal(sources[i].Id, header.AssetId);
                byte[] payload = AssetFile.ReadPayload(sources[i].Out, header);
                uint format = BitConverter.ToUInt32(payload, 16 + 12);
                Assert.Equal(i % 2 == 0 ? 2u : 4u, format); // PackedMask 不透明 = Bc1(2) / NormalMap = Bc5(4)
            }
        }

        private (string Path, AssetId Id) WriteSource(
            AssetTypeRegistry types, int width, int height, Action<Texture2DAsset> configure,
            Func<int, int, (byte R, byte G, byte B, byte A)> shade)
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
                    Format = TextureSourceFormat.RGBA8,
                    Pixels = new AssetBulkData(pixels),
                },
            };
            configure(asset);
            AssetId id = AssetId.New();
            string path = TempPath("src");
            File.WriteAllBytes(path, new AssetSerializer(types).Write(asset, id, editorMetadata: null));
            return (path, id);
        }

        private static AssetTypeRegistry NewRegistry()
        {
            var types = new AssetTypeRegistry();
            types.RegisterType(new AssetTypeDescriptor { Type = typeof(Texture2DAsset), DisplayName = "Texture" });
            return types;
        }

        private string TempPath(string tag)
        {
            string path = Path.Combine(Path.GetTempPath(), $"ZenTexHost_{tag}_{Guid.NewGuid():N}.znasset");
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
        private static string? FindTool(string fileName)
        {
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
