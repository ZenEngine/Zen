using System;
using System.IO;
using Xunit;
using ZenEditor.Core.Assets;

namespace ZenEditor.Tests
{
    /// <summary>画像ドロップ(.tga/.jpg)→ <see cref="Texture2DAsset"/> 生成の経路を検証する。</summary>
    public class TextureImporterTests : IDisposable
    {
        private readonly string _path;

        public TextureImporterTests()
        {
            _path = Path.Combine(Path.GetTempPath(), "ZenTex_" + Guid.NewGuid().ToString("N") + ".tga");
        }

        // ヘッダ + 実ピクセル(32bit truecolor)入りの完全な TGA。import がフル decode するので必須。
        private static byte[] ValidTga(int width, int height)
        {
            var data = new byte[18 + width * height * 4];
            data[2] = 2;  // truecolor
            data[12] = (byte)(width & 0xFF);
            data[13] = (byte)(width >> 8);
            data[14] = (byte)(height & 0xFF);
            data[15] = (byte)(height >> 8);
            data[16] = 32; // depth
            return data;
        }

        [Fact]
        public void CanImport_Tga()
        {
            Assert.True(new TextureImporter().CanImport(".tga"));
            Assert.True(new TextureImporter().CanImport(".TGA"));
        }

        [Fact]
        public void CanImport_JpegExtensions()
        {
            Assert.True(new TextureImporter().CanImport(".jpg"));
            Assert.True(new TextureImporter().CanImport(".jpeg"));
            Assert.True(new TextureImporter().CanImport(".JPG"));
            Assert.True(new TextureImporter().CanImport(".png"));
        }

        // in-process importer を直接走らせる(runner は service の private なので、テストは Import を直接呼ぶ)。
        private static AssetImportResult RunImporter(IInProcessAssetImporter importer, string path) =>
            importer.Import(new AssetImportContext { SourcePath = path });

        [Fact]
        public void Import_Tga_DecodesToNormalizedPixels()
        {
            File.WriteAllBytes(_path, ValidTga(4, 4));

            AssetImportResult result = RunImporter(new TextureImporter(), _path);

            Assert.True(result.Success);
            Asset asset = Assert.Single(result.Assets);
            var texture = Assert.IsType<Texture2DAsset>(asset);
            Assert.Equal(Path.GetFileNameWithoutExtension(_path), texture.Name);

            // 正規化ピクセル(RGBA8)が格納されている(元 .tga コンテナではない)。
            Assert.NotNull(texture.SourceData);
            Assert.Equal(4, texture.SourceData!.Width);
            Assert.Equal(4, texture.SourceData.Height);
            Assert.Equal(ZenEditor.Image.TextureSourceFormat.RGBA8, texture.SourceData.Format);
            Assert.NotNull(texture.SourceData.Pixels);
            Assert.Equal(4 * 4 * 4, texture.SourceData.Pixels.Load().Length);
        }

        [Fact]
        public void AddressMode_RoundTripsThroughZtfs()
        {
            // AddressMode(enum)が ZTFS(名前キー+[ZnProperty])で往復すること。既定は Wrap(=0・従来挙動)。
            var types = new AssetTypeRegistry();
            types.RegisterType(new AssetTypeDescriptor { Type = typeof(Texture2DAsset), DisplayName = "Texture" });
            var serializer = new AssetSerializer(types);

            var asset = new Texture2DAsset { AddressMode = TextureAddress.Mirror };
            string path = Path.Combine(Path.GetTempPath(), "ZenTexAddr_" + Guid.NewGuid().ToString("N") + ".znasset");
            try
            {
                File.WriteAllBytes(path, serializer.Write(asset, AssetId.New(), editorMetadata: null));
                var restored = Assert.IsType<Texture2DAsset>(serializer.Read(path));
                Assert.Equal(TextureAddress.Mirror, restored.AddressMode);

                Assert.Equal(TextureAddress.Wrap, new Texture2DAsset().AddressMode); // 既定 = Wrap
            }
            finally
            {
                try { File.Delete(path); } catch { }
            }
        }

        [Fact]
        public void Import_Jpeg_DecodesToNormalizedPixels()
        {
            // 赤一色 8x8 を JPEG で書き出し、import が RGBA8 へ展開することを確認する。
            const int size = 8;
            var rgba = new byte[size * size * 4];
            for (int i = 0; i < size * size; i++)
            {
                rgba[(i * 4) + 0] = 200;
                rgba[(i * 4) + 3] = 255;
            }
            string path = Path.ChangeExtension(_path, ".jpg");
            File.WriteAllBytes(path, ZenEditor.Image.JpegEncoder.EncodeRgba(rgba, size, size, quality: 90));
            try
            {
                AssetImportResult result = RunImporter(new TextureImporter(), path);

                Assert.True(result.Success);
                var texture = Assert.IsType<Texture2DAsset>(Assert.Single(result.Assets));
                Assert.NotNull(texture.SourceData);
                Assert.Equal(size, texture.SourceData!.Width);
                Assert.Equal(size, texture.SourceData.Height);
                Assert.Equal(ZenEditor.Image.TextureSourceFormat.RGBA8, texture.SourceData.Format);
                Assert.NotNull(texture.SourceData.Pixels);
                byte[] pixels = texture.SourceData.Pixels.Load();
                Assert.Equal(size * size * 4, pixels.Length);
                Assert.InRange(pixels[0], 185, 215); // 量子化誤差ぶんの許容。
                Assert.Equal(255, pixels[3]);
            }
            finally
            {
                try { File.Delete(path); } catch { }
            }
        }

        [Fact]
        public void Import_InvalidJpeg_Fails()
        {
            string path = Path.ChangeExtension(_path, ".jpg");
            File.WriteAllBytes(path, new byte[] { 0xFF, 0xD8, 0x00, 0x01 });
            try
            {
                Assert.False(RunImporter(new TextureImporter(), path).Success);
            }
            finally
            {
                try { File.Delete(path); } catch { }
            }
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
