using System;
using System.IO;
using Xunit;
using ZenEditor.Core.Assets;

namespace ZenEditor.Tests
{
    /// <summary>AssetSerializer: 編集プロパティ(payload)+ bulk を .znasset へ往復。</summary>
    public class AssetSerializerTests : IDisposable
    {
        private readonly string _path = Path.Combine(Path.GetTempPath(), "ZenSer_" + Guid.NewGuid().ToString("N") + ".znasset");

        private static AssetSerializer MakeSerializer()
        {
            var types = new AssetTypeRegistry();
            types.RegisterType(new AssetTypeDescriptor { Type = typeof(Texture2DAsset), DisplayName = "Texture" });
            return new AssetSerializer(types);
        }

        [Fact]
        public void Write_Read_RoundTripsProperties()
        {
            AssetSerializer serializer = MakeSerializer();
            var asset = new Texture2DAsset
            {
                Compression = TextureCompression.NormalMap,
                MipGen = MipGenSettings.Sharpen,
                MaxTextureSize = 512,
                CompressionQuality = 0.5,
            };
            File.WriteAllBytes(_path, serializer.Write(asset, AssetId.New(), editorMetadata: null));

            var loaded = serializer.Read(_path) as Texture2DAsset;
            Assert.NotNull(loaded);
            Assert.Equal(TextureCompression.NormalMap, loaded!.Compression);
            Assert.Equal(MipGenSettings.Sharpen, loaded.MipGen);
            Assert.Equal(512, loaded.MaxTextureSize);
            Assert.Equal(0.5, loaded.CompressionQuality);
        }

        [Fact]
        public void Write_EmbedsBulk_AlongsideProps()
        {
            AssetSerializer serializer = MakeSerializer();
            byte[] pixels = { 1, 2, 3, 4, 5, 6, 7, 8 }; // 2x1 RGBA8
            var asset = new Texture2DAsset
            {
                Compression = TextureCompression.NormalMap,
                SourceData = new TextureSourceData
                {
                    Width = 2,
                    Height = 1,
                    Format = ZenEditor.Image.TextureSourceFormat.RGBA8,
                    Pixels = new AssetBulkData(pixels),
                },
            };
            File.WriteAllBytes(_path, serializer.Write(asset, AssetId.New(), editorMetadata: null));

            // props(Compression)+ ソースのメタ(W/H/Format)は payload にシリアライズされ復元される。
            var loaded = (Texture2DAsset)serializer.Read(_path)!;
            Assert.Equal(TextureCompression.NormalMap, loaded.Compression);
            Assert.NotNull(loaded.SourceData);
            Assert.Equal(2, loaded.SourceData!.Width);
            Assert.Equal(1, loaded.SourceData.Height);
            Assert.Equal(ZenEditor.Image.TextureSourceFormat.RGBA8, loaded.SourceData.Format);

            // ピクセルは bulk に「生のまま」(blob ヘッダ無し)入っている。
            Assert.True(AssetFile.TryReadHeader(_path, out AssetFileHeader header));
            BulkChunkRef chunk = Assert.Single(header.BulkChunks);
            Assert.Equal(pixels, AssetFile.ReadBulkChunk(_path, chunk));
        }

        [Fact]
        public void Write_EmbedsThumbnail()
        {
            AssetSerializer serializer = MakeSerializer();
            byte[] pixels = new byte[4 * 4 * 4];
            for (int i = 0; i < pixels.Length; i++)
            {
                pixels[i] = (byte)i;
            }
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
            File.WriteAllBytes(_path, serializer.Write(asset, AssetId.New(), editorMetadata: null));

            // Thumbnail セクションが焼かれ、遅延読みできる。中身は JPEG(4x4 は縮小なし)。
            Assert.True(AssetFile.TryReadHeader(_path, out AssetFileHeader header));
            Assert.True(header.ThumbnailLength > 0);
            byte[] blob = AssetFile.ReadThumbnail(_path, header);
            Assert.True(blob.Length > 2 && blob[0] == 0xFF && blob[1] == 0xD8); // JPEG SOI
            Assert.True(JpegDimensions.TryGet(blob, out int w, out int h));
            Assert.Equal(4, w);
            Assert.Equal(4, h);
        }

        public void Dispose()
        {
            try { File.Delete(_path); } catch { }
        }
    }
}
