using System;
using System.Collections.Generic;
using System.IO;
using System.Threading.Tasks;
using Xunit;
using ZenEditor.Core;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;

namespace ZenEditor.Tests
{
    /// <summary>
    /// 別のソースファイルでの差し替え(<see cref="AssetImportService.ReplaceInPlace"/>。<c>zen assets import --replace</c> の本体):
    /// AssetId を保って中身と取り込み元を新しいファイルへ替える。型が違うソースは既存を触らずに失敗する。
    /// </summary>
    public sealed class ImportReplaceTests : IDisposable
    {
        private readonly string _tmp;
        private readonly string _contentRoot; // 仮想 /TestRoot の実体

        public ImportReplaceTests()
        {
            _tmp = Path.Combine(Path.GetTempPath(), "ZenImportReplace_" + Guid.NewGuid().ToString("N"));
            _contentRoot = Path.Combine(_tmp, "Content");
            Directory.CreateDirectory(_contentRoot);
        }

        public void Dispose()
        {
            try { Directory.Delete(_tmp, recursive: true); } catch (IOException) { /* best effort */ }
        }

        [Fact]
        public async Task Replace_KeepsAssetId_AndTakesNewPixelsAndSource()
        {
            AssetImportService svc = await MakeServiceAsync();
            string first = WriteTga("v1/tex.tga", 2, 2, 10);
            string? created = svc.ImportInto("/TestRoot", first);
            Assert.Equal("/TestRoot/tex.znasset", created);
            string real = Path.Combine(_contentRoot, "tex.znasset");
            Assert.True(AssetFile.TryReadHeader(real, out AssetFileHeader before));

            string second = WriteTga("v2/tex.tga", 4, 4, 200); // 同じ名前・別の場所・別の大きさ
            Assert.True(svc.ReplaceInPlace(real, second, out string error), error);

            Assert.True(AssetFile.TryReadHeader(real, out AssetFileHeader after));
            Assert.Equal(before.AssetId, after.AssetId);
            Assert.Single(Directory.GetFiles(_contentRoot, "*.znasset")); // 「tex 2」を作らない
            var texture = Assert.IsType<Texture2DAsset>(MakeSerializer().Read(real));
            Assert.Equal(4, texture.SourceData!.Width);
            AssetImportInfo? info = AssetImportInfo.TryParse(after.EditorMetadata);
            Assert.NotNull(info);
            Assert.True(info!.TryResolveSource(new SourceRootRegistry(), out string source));
            Assert.Equal(Path.GetFullPath(second), Path.GetFullPath(source));
        }

        [Fact]
        public async Task Replace_KeepsSettingsEditedOnTheAsset()
        {
            AssetImportService svc = await MakeServiceAsync();
            Assert.NotNull(svc.ImportInto("/TestRoot", WriteTga("v1/mask.tga", 2, 2, 10)));
            string real = Path.Combine(_contentRoot, "mask.znasset");

            // 取り込んだ後に詳細パネルで変えた設定(インポータの既定と違う値)
            AssetSerializer serializer = MakeSerializer();
            var edited = Assert.IsType<Texture2DAsset>(serializer.Read(real));
            Assert.NotEqual(TextureCompression.PackedMask, edited.Compression);
            edited.Compression = TextureCompression.PackedMask;
            edited.FlipGreenChannel = true;
            edited.AddressMode = TextureAddress.Clamp;
            Assert.True(AssetFile.TryReadHeader(real, out AssetFileHeader header));
            File.WriteAllBytes(real, serializer.Write(edited, header.AssetId, header.EditorMetadata));

            Assert.True(svc.ReplaceInPlace(real, WriteTga("v2/mask.tga", 4, 4, 200), out string error), error);

            var replaced = Assert.IsType<Texture2DAsset>(MakeSerializer().Read(real));
            Assert.Equal(4, replaced.SourceData!.Width); // 中身は新しいソース
            Assert.Equal(TextureCompression.PackedMask, replaced.Compression); // 設定は残る
            Assert.True(replaced.FlipGreenChannel);
            Assert.Equal(TextureAddress.Clamp, replaced.AddressMode);
        }

        [Fact]
        public async Task Replace_WithDifferentAssetType_FailsAndLeavesExistingUntouched()
        {
            AssetImportService svc = await MakeServiceAsync();
            Assert.NotNull(svc.ImportInto("/TestRoot", WriteTga("env.tga", 2, 2, 10)));
            string real = Path.Combine(_contentRoot, "env.znasset");
            byte[] before = File.ReadAllBytes(real);

            string hdr = Path.Combine(_tmp, "env.hdr");
            File.WriteAllBytes(hdr, MakeTinyHdr(16, 8)); // TextureCube になるソース

            Assert.False(svc.ReplaceInPlace(real, hdr, out string error));
            Assert.Contains("another type", error);
            Assert.Equal(before, File.ReadAllBytes(real));
        }

        // ===== 道具 =====

        // 1 色で塗った TGA(32bit truecolor)。
        private string WriteTga(string relative, int width, int height, byte value)
        {
            string path = Path.Combine(_tmp, relative);
            Directory.CreateDirectory(Path.GetDirectoryName(path)!);
            var data = new byte[18 + width * height * 4];
            data[2] = 2; // truecolor
            data[12] = (byte)width;
            data[14] = (byte)height;
            data[16] = 32;
            for (int i = 18; i < data.Length; i++)
            {
                data[i] = value;
            }
            File.WriteAllBytes(path, data);
            return path;
        }

        // 小さな緯度経度の .hdr(非 RLE・1.0 のグレー)。
        private static byte[] MakeTinyHdr(int width, int height)
        {
            using var ms = new MemoryStream();
            byte[] header = System.Text.Encoding.ASCII.GetBytes($"#?RADIANCE\nFORMAT=32-bit_rle_rgbe\n\n-Y {height} +X {width}\n");
            ms.Write(header, 0, header.Length);
            for (int i = 0; i < width * height; i++)
            {
                ms.WriteByte(128); ms.WriteByte(128); ms.WriteByte(128); ms.WriteByte(129);
            }
            return ms.ToArray();
        }

        private static AssetSerializer MakeSerializer()
        {
            var types = new AssetTypeRegistry();
            types.RegisterType(new AssetTypeDescriptor { Type = typeof(Texture2DAsset), DisplayName = "Texture 2D" });
            types.RegisterType(new AssetTypeDescriptor { Type = typeof(TextureCubeAsset), DisplayName = "Texture Cube" });
            return new AssetSerializer(types);
        }

        private async Task<AssetImportService> MakeServiceAsync()
        {
            var reg = new AssetImporterRegistry();
            reg.RegisterImporter(new TextureImporter());
            reg.RegisterImporter(new TextureCubeImporter());
            var mount = new ContentMount(new List<PathPair>
            {
                new() { RootPath = "/TestRoot", ContentPath = _contentRoot },
            });
            var db = new ContentDatabase(mount, new ManagedDirectoryEnumerator(), sync: null);
            await db.ScanAsync();
            AssetSerializer serializer = MakeSerializer();
            var manager = new AssetManager(serializer, db, mount, db, new AssetSessionRegistry());
            return new AssetImportService(reg, new SourceRootRegistry(), db, mount, serializer, manager);
        }
    }
}
