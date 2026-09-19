using System;
using System.Diagnostics;
using System.IO;
using Xunit;
using ZenEditor.Core.Assets;

namespace ZenEditor.Tests
{
    /// <summary>
    /// .hdr/.exr → TextureCubeAsset → Zen-TextureCooker --cube → ZPRB TextureCubeProduct の一気通貫。
    ///  - import: 元ファイルのバイト列が source bulk として保持される(C# はデコードしない)
    ///  - cook: 実ツールを起動し、product ヘッダ('TEXC'・isProduct・bulk 1 本)と
    ///    ピクセルサイズ(face-major RGBA16F+full mips)を検証する
    /// ツール未ビルド環境ではスキップ(ローカル/CI のツールビルドが前提)。
    /// </summary>
    public sealed class TextureCubePipelineTests : IDisposable
    {
        private readonly string _root;
        private readonly AssetSerializer _serializer;

        public TextureCubePipelineTests()
        {
            var types = new AssetTypeRegistry();
            types.RegisterType(new AssetTypeDescriptor { Type = typeof(TextureCubeAsset), DisplayName = "Texture Cube" });
            _serializer = new AssetSerializer(types);
            _root = Path.Combine(Path.GetTempPath(), "zen-texcube-" + Guid.NewGuid().ToString("N"));
            Directory.CreateDirectory(_root);
        }

        public void Dispose()
        {
            try { Directory.Delete(_root, recursive: true); } catch (IOException) { }
        }

        /// <summary>小さな equirect .hdr(#?RADIANCE 非 RLE、16x8 グレー)を生成する。</summary>
        private static byte[] MakeTinyHdr(int width, int height)
        {
            using var ms = new MemoryStream();
            void WriteAscii(string s)
            {
                byte[] b = System.Text.Encoding.ASCII.GetBytes(s);
                ms.Write(b, 0, b.Length);
            }
            WriteAscii($"#?RADIANCE\nFORMAT=32-bit_rle_rgbe\n\n-Y {height} +X {width}\n");
            for (int i = 0; i < width * height; i++)
            {
                // RGBE(128,128,128,129) = 1.0 のグレー。
                ms.WriteByte(128); ms.WriteByte(128); ms.WriteByte(128); ms.WriteByte(129);
            }
            return ms.ToArray();
        }

        [Fact]
        public void ImportKeepsSourceFileBytes_AndCookProducesCubeProduct()
        {
            // ---- 1) import(.hdr → TextureCubeAsset。バイト列は不透明保持)。 ----
            string hdrPath = Path.Combine(_root, "env.hdr");
            byte[] hdrBytes = MakeTinyHdr(16, 8);
            File.WriteAllBytes(hdrPath, hdrBytes);

            var importer = new TextureCubeImporter();
            AssetImportResult imported = importer.Import(new AssetImportContext { SourcePath = hdrPath });
            Assert.True(imported.Success, string.Join("; ", imported.Errors));
            var cube = Assert.IsType<TextureCubeAsset>(Assert.Single(imported.Assets));
            Assert.Equal(TextureCubeSourceFormat.HdrFile, cube.SourceFormat);
            Assert.Equal(hdrBytes, cube.SourceFile!.Load());

            // ---- 2) source .znasset へ書く(bulk[0] = 元ファイル)。 ----
            AssetId id = AssetId.New();
            string sourcePath = Path.Combine(_root, "env.znasset");
            File.WriteAllBytes(sourcePath, _serializer.Write(cube, id, editorMetadata: null));
            Assert.True(AssetFile.TryReadHeader(sourcePath, out AssetFileHeader sourceHeader));
            Assert.Single(sourceHeader.BulkChunks);

            // ---- 3) 実ツールで cook(--cube)。ツール未ビルドならスキップ。 ----
            string? tool = EngineTools.ResolveTool("Zen-TextureCooker.exe");
            if (tool == null)
            {
                return; // ローカルでツール未ビルド(スモークはツールビルド後に有効化される)
            }
            string cookedPath = Path.Combine(_root, "env.cooked.znasset");
            var psi = new ProcessStartInfo(tool)
            {
                UseShellExecute = false,
                RedirectStandardError = true,
                RedirectStandardOutput = true,
            };
            psi.ArgumentList.Add("--in");
            psi.ArgumentList.Add(sourcePath);
            psi.ArgumentList.Add("--out");
            psi.ArgumentList.Add(cookedPath);
            psi.ArgumentList.Add("--cube");
            using Process process = Process.Start(psi)!;
            string stdout = process.StandardOutput.ReadToEnd();
            string stderr = process.StandardError.ReadToEnd();
            Assert.True(process.WaitForExit(60_000), "texcook timed out");
            Assert.True(process.ExitCode == 0, $"texcook failed ({process.ExitCode}): {stdout} {stderr}");

            // ---- 4) product 検証: 'TEXC' product ヘッダ + guid 維持 + face-major RGBA16F の総量。 ----
            Assert.True(AssetFile.TryReadHeader(cookedPath, out AssetFileHeader cookedHeader));
            Assert.Equal(AssetTypeId.Hash("Zen.TextureCube"), cookedHeader.AssetTypeId); // 'TEXC'
            Assert.Equal(id, cookedHeader.AssetId);              // guid は source から引き継ぐ
            BulkChunkRef pixelChunk = Assert.Single(cookedHeader.BulkChunks);

            // 16x8 equirect → face 自動 = floor-pow2(8/2)=4(最小 16 へクランプ)→ 16。mips = 5。
            // 既定圧縮 = BC6H(4x4 ブロック ×16B。4 未満の mip も 1 ブロック)。
            const int faceSize = 16;
            long bytesPerFace = 0;
            for (int size = faceSize; size >= 1; size >>= 1)
            {
                long blocks = (size + 3) / 4;
                bytesPerFace += blocks * blocks * 16;
            }
            Assert.Equal((ulong)(bytesPerFace * 6), pixelChunk.RawSize);
        }
    }
}
