using System;
using System.Diagnostics;
using System.IO;
using Xunit;
using ZenEditor.Core.Assets;

namespace ZenEditor.Tests
{
    /// <summary>
    /// 外部地形クッカー(Zen-TerrainCooker.exe)の統合検証。エディタが書いた TerrainAsset source .znasset
    /// (payload = ZTFS v2 のパラメータ、bulk[0] = .r16)をツールに焼かせ、cooked が (a) guid を引き継ぎ
    /// (b) 'TRRN' 型 ID (c) ZPRB product (d) ノード数ぶんの bulk(+物理)を持つことを確認する。
    /// exe が未ビルドなら skip 相当。
    /// </summary>
    public sealed class TerrainCookToolTests : IDisposable
    {
        private readonly string _src = Path.Combine(Path.GetTempPath(), "ZenTerrainSrc_" + Guid.NewGuid().ToString("N") + ".znasset");
        private readonly string _cooked = Path.Combine(Path.GetTempPath(), "ZenTerrainCooked_" + Guid.NewGuid().ToString("N") + ".znasset");

        [Fact]
        public void Cook_R16Source_ProducesQuadtreeProduct()
        {
            string? exe = FindTool("Zen-TerrainCooker.exe");
            if (exe == null)
            {
                return;
            }

            // 513×513 の .r16(2×2 セクタ)。
            const int side = 513;
            byte[] raw = new byte[side * side * 2];
            for (int z = 0; z < side; z++)
            {
                for (int x = 0; x < side; x++)
                {
                    double v = 0.5 + 0.25 * Math.Sin(x * 0.03) * Math.Cos(z * 0.025);
                    ushort u = (ushort)Math.Clamp((int)(v * 65535.0), 0, 65535);
                    int i = (z * side + x) * 2;
                    raw[i] = (byte)(u & 0xFF);
                    raw[i + 1] = (byte)(u >> 8);
                }
            }
            var types = new AssetTypeRegistry();
            types.RegisterType(new AssetTypeDescriptor { Type = typeof(TerrainAsset), DisplayName = "Terrain" });
            var asset = new TerrainAsset
            {
                SourceFormat = TerrainSourceFormat.R16,
                SourceWidth = side,
                SourceHeight = side,
                SectorsX = 0, // 自動(513 → 2)
                SectorsZ = 0,
                HeightScale = 50.0f,
                HeightOffset = -10.0f,
                SourceFile = new AssetBulkData(raw),
            };
            asset.Layers.Add(new TerrainLayer { TilingMeters = 8.0f });
            AssetId id = AssetId.New();
            File.WriteAllBytes(_src, new AssetSerializer(types).Write(asset, id, editorMetadata: null));

            int exit = RunTool(exe, "--in", _src, "--out", _cooked);
            Assert.Equal(0, exit);
            Assert.True(File.Exists(_cooked));

            Assert.True(AssetFile.TryReadHeader(_cooked, out AssetFileHeader header));
            Assert.Equal(id, header.AssetId);
            Assert.Equal(0x4E525254u, header.AssetTypeId); // 'TRRN'(kTerrainAssetTypeId)
            // 2×2 セクタ・5 段 = LOD0:4 + LOD1:1 + LOD2:1 + LOD3:1 + LOD4:1 = 8 ノード → 8 高さ bulk + 物理 1。
            Assert.Equal(9, header.BulkChunks.Count);
            Assert.Equal(257 * 257 * 2, AssetFile.ReadBulkChunk(_cooked, header.BulkChunks[0]).Length);
            Assert.Equal(4 * 257 * 257 * 4, AssetFile.ReadBulkChunk(_cooked, header.BulkChunks[8]).Length);

            byte[] payload = AssetFile.ReadPayload(_cooked, header);
            Assert.Equal(0x42525A50u, BitConverter.ToUInt32(payload, 0)); // 'ZPRB'
        }

        private static int RunTool(string exe, params string[] args)
        {
            var psi = new ProcessStartInfo(exe) { UseShellExecute = false, CreateNoWindow = true };
            foreach (string a in args) { psi.ArgumentList.Add(a); }
            using Process? p = Process.Start(psi);
            Assert.NotNull(p);
            Assert.True(p!.WaitForExit(120_000), "terraincook did not exit in time");
            return p.ExitCode;
        }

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
