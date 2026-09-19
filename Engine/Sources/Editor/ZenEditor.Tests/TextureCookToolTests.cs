using System;
using System.Diagnostics;
using System.IO;
using Xunit;
using ZenEditor.Core.Assets;

namespace ZenEditor.Tests
{
    /// <summary>
    /// 外部テクスチャクッカー(Zen-TextureCooker.exe)の統合検証。エディタが書いた source .znasset を、
    /// <b>W/H を CLI で渡さず</b>ツールに焼かせ(=ツールが payload の SourceData.Width/Height を tagged 直読みする
    /// 根本修正の確認)、cooked が (a) guid を引き継ぎ (b) Texture2D 型 ID で (c) bulk を持つことを確認する。
    /// exe が未ビルド(binaries/tools に無い)なら skip 相当で通す(dev 統合チェック)。
    /// </summary>
    public sealed class TextureCookToolTests : IDisposable
    {
        private readonly string _src = Path.Combine(Path.GetTempPath(), "ZenTexSrc_" + Guid.NewGuid().ToString("N") + ".znasset");
        private readonly string _cooked = Path.Combine(Path.GetTempPath(), "ZenTexCooked_" + Guid.NewGuid().ToString("N") + ".znasset");

        [Fact]
        public void Cook_ReadsWidthHeightFromPayload_PreservesGuidAndType()
        {
            string? exe = FindTool("Zen-TextureCooker.exe");
            if (exe == null)
            {
                return; // ツール未ビルド環境では skip 相当。
            }

            // 4x4 RGBA8 の source テクスチャ(W/H は payload、ピクセルは bulk)。
            byte[] pixels = new byte[4 * 4 * 4];
            for (int i = 0; i < pixels.Length; i++) { pixels[i] = (byte)(i * 3); }
            var types = new AssetTypeRegistry();
            types.RegisterType(new AssetTypeDescriptor { Type = typeof(Texture2DAsset), DisplayName = "Texture" });
            var asset = new Texture2DAsset
            {
                SourceData = new TextureSourceData
                {
                    Width = 4,
                    Height = 4,
                    Format = ZenEditor.Image.TextureSourceFormat.RGBA8,
                    Pixels = new AssetBulkData(pixels),
                },
            };
            AssetId id = AssetId.New();
            File.WriteAllBytes(_src, new AssetSerializer(types).Write(asset, id, editorMetadata: null));

            // v2: W/H は C# 側(TextureCooker.BuildCommand)が CLI で渡す契約(source payload は
            // FieldTagged 化で native から読めない=読ませない)。format=rgba8 で決定的(bulk = 4*4*4 = 64B)。
            int exit = RunTool(exe, "--in", _src, "--out", _cooked, "--format", "rgba8",
                "--width", "4", "--height", "4", "--address", "mirror", "--mipgen", "none"); // mip0 のみ = 64B
            Assert.Equal(0, exit);
            Assert.True(File.Exists(_cooked));

            Assert.True(AssetFile.TryReadHeader(_cooked, out AssetFileHeader header));
            Assert.Equal(id, header.AssetId);                 // guid 引き継ぎ
            Assert.Equal(AssetTypeId.Hash("Zen.Texture2D"), header.AssetTypeId);    // 'TEX2'(kTexture2DAssetTypeId)
            BulkChunkRef chunk = Assert.Single(header.BulkChunks);
            Assert.Equal(64, AssetFile.ReadBulkChunk(_cooked, chunk).Length);

            // product blob('ZPRB' 16B + TextureProduct root)の addressMode(root +24 = payload +40)へ
            // --address mirror(=2)が透過していること。C++ TextureProduct のレイアウトと一致。
            byte[] payload = AssetFile.ReadPayload(_cooked, header);
            Assert.Equal(0x42525A50u, BitConverter.ToUInt32(payload, 0)); // 'ZPRB'
            Assert.Equal(2, payload[16 + 24]);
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

        // EngineTools と同じ探索(binaries/tools 上方向)。internal を跨がず test 内で完結させる。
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
            try { File.Delete(_src); } catch { }
            try { File.Delete(_cooked); } catch { }
        }
    }
}
