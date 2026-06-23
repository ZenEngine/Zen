using System;
using System.IO;
using Xunit;
using ZenEditor.Core.Assets;

namespace ZenEditor.Tests
{
    /// <summary>.tga ドロップ → <see cref="Texture2DAsset"/> 生成の経路を検証する。</summary>
    public class TextureImporterTests : IDisposable
    {
        private readonly string _path;

        public TextureImporterTests()
        {
            _path = Path.Combine(Path.GetTempPath(), "ZenTex_" + Guid.NewGuid().ToString("N") + ".tga");
        }

        private static byte[] ValidTgaHeader(int width, int height)
        {
            var h = new byte[18];
            h[2] = 2;  // truecolor
            h[12] = (byte)(width & 0xFF);
            h[13] = (byte)(width >> 8);
            h[14] = (byte)(height & 0xFF);
            h[15] = (byte)(height >> 8);
            h[16] = 32; // depth
            return h;
        }

        [Fact]
        public void CanImport_Tga()
        {
            Assert.True(new TextureImporter().CanImport(".tga"));
            Assert.True(new TextureImporter().CanImport(".TGA"));
        }

        // in-process job をそのまま実行する(runner は service の private になったので、テストは job を直接走らせる)。
        private static AssetImportResult RunImporter(IAssetImporter importer, string path)
        {
            var job = (InProcessAssetImportJob)importer.CreateJob(new AssetImportContext { SourcePath = path });
            return job.Execute(job.Context);
        }

        [Fact]
        public void Import_Tga_ProducesTexture2DAsset()
        {
            File.WriteAllBytes(_path, ValidTgaHeader(4, 4));

            AssetImportResult result = RunImporter(new TextureImporter(), _path);

            Assert.True(result.Success);
            IAsset asset = Assert.Single(result.Assets);
            var texture = Assert.IsType<Texture2DAsset>(asset);
            Assert.Equal(Path.GetFileNameWithoutExtension(_path), texture.Name);
        }

        [Fact]
        public void Import_InvalidTga_Fails()
        {
            File.WriteAllBytes(_path, new byte[] { 1, 2, 3 }); // 18B 未満
            Assert.False(RunImporter(new TextureImporter(), _path).Success);
        }

        public void Dispose()
        {
            try { File.Delete(_path); } catch { }
        }
    }
}
