using System;
using System.Collections.Generic;
using System.IO;
using Xunit;
using ZenEditor.App.ViewModels;
using ZenEditor.Core.Assets;
using ZenEditor.Image;

namespace ZenEditor.Tests
{
    /// <summary>
    /// Texture2DAsset.FlipGreenChannel(OpenGL 流 ⇔ DirectX 流の法線マップ)。
    /// cook(Zen-TextureCookHost.dll)が G を反転して焼くこと、テクスチャビューアの表示も同じく反転すること、
    /// 設定がアセットの保存で失われないこと。
    /// </summary>
    public sealed class TextureFlipGreenChannelTests : IDisposable
    {
        private readonly List<string> _temp = new();

        [Theory]
        [InlineData(TextureCompression.Uncompressed)]
        [InlineData(TextureCompression.NormalMap)]
        public void Cook_FlipGreen_EqualsCookingAGreenInvertedSource(TextureCompression compression)
        {
            // 「元のソース + Flip 有り」の産物 ==「G を反転したソース + Flip 無し」の産物(バイト一致)。
            // 反転が mip 生成・圧縮より前に入っていれば全 mip・全形式で一致する。Flip 無しの元ソースとは一致しない(前提)。
            var types = new AssetTypeRegistry();
            types.RegisterType(new AssetTypeDescriptor { Type = typeof(Texture2DAsset), DisplayName = "Texture" });
            AssetId id = AssetId.New();
            Func<int, int, byte> green = (x, y) => (byte)((x * 7 + y * 3) & 0xFF);

            string flipped = Cook(types, id, compression, flip: true, (x, y) => green(x, y));
            string inverted = Cook(types, id, compression, flip: false, (x, y) => (byte)(255 - green(x, y)));
            string plain = Cook(types, id, compression, flip: false, (x, y) => green(x, y));
            Assert.Equal(File.ReadAllBytes(inverted), File.ReadAllBytes(flipped));
            Assert.NotEqual(File.ReadAllBytes(plain), File.ReadAllBytes(flipped));
        }

        [Fact]
        public void ViewerCompose_FlipGreen_InvertsOnlyGreen()
        {
            byte[] rgba = { 10, 20, 30, 40 };
            byte[] normal = TextureViewerViewModel.ComposeDisplay(rgba, 1, 1, true, true, true, true);
            byte[] flipped = TextureViewerViewModel.ComposeDisplay(rgba, 1, 1, true, true, true, true, flipGreen: true);
            // 出力は BGRA8。
            Assert.Equal(new byte[] { 30, 20, 10, 40 }, normal);
            Assert.Equal(new byte[] { 30, 235, 10, 40 }, flipped);
            // G だけを表示する単色モードでも反転後の値。
            byte[] greenOnly = TextureViewerViewModel.ComposeDisplay(rgba, 1, 1, false, true, false, false, flipGreen: true);
            Assert.Equal(new byte[] { 235, 235, 235, 255 }, greenOnly);
        }

        [Fact]
        public void Viewer_FlipGreenChannel_RebuildsDisplay()
        {
            var vm = new TextureViewerViewModel();
            vm.SetSource(new TexturePixelSource(1, 1, new byte[] { 0, 100, 0, 255 }));
            Assert.Equal(100, vm.Display!.Bgra[1]);
            vm.FlipGreenChannel = true; // アセットの設定変更(Binding 経由)で表示が作り直される
            Assert.Equal(155, vm.Display!.Bgra[1]);
        }

        [Fact]
        public void Asset_FlipGreenChannel_RoundTrips()
        {
            var types = new AssetTypeRegistry();
            types.RegisterType(new AssetTypeDescriptor { Type = typeof(Texture2DAsset), DisplayName = "Texture" });
            var serializer = new AssetSerializer(types);
            AssetId id = AssetId.New();
            byte[] bytes = serializer.Write(new Texture2DAsset { FlipGreenChannel = true }, id, editorMetadata: null);
            string path = TempPath("roundtrip");
            File.WriteAllBytes(path, bytes);
            var loaded = (Texture2DAsset)serializer.Read(path)!;
            Assert.True(loaded.FlipGreenChannel);
        }

        private string Cook(AssetTypeRegistry types, AssetId id, TextureCompression compression, bool flip,
            Func<int, int, byte> green)
        {
            const int size = 64;
            byte[] pixels = new byte[size * size * 4];
            for (int y = 0; y < size; y++)
            {
                for (int x = 0; x < size; x++)
                {
                    int i = (y * size + x) * 4;
                    pixels[i + 0] = (byte)(x * 4);
                    pixels[i + 1] = green(x, y);
                    pixels[i + 2] = 200;
                    pixels[i + 3] = 255;
                }
            }
            var asset = new Texture2DAsset
            {
                Compression = compression,
                FlipGreenChannel = flip,
                SourceData = new TextureSourceData
                {
                    Width = size,
                    Height = size,
                    Format = TextureSourceFormat.RGBA8,
                    Pixels = new AssetBulkData(pixels),
                },
            };
            string src = TempPath("src");
            File.WriteAllBytes(src, new AssetSerializer(types).Write(asset, id, editorMetadata: null));
            string output = TempPath("out");
            AssetCookResult result = new TextureCooker(types).Cook(new AssetCookContext { AssetFilePath = src, OutputPath = output });
            Assert.True(result.Success, string.Join("; ", result.Errors));
            return output;
        }

        private string TempPath(string tag)
        {
            string path = Path.Combine(Path.GetTempPath(), $"ZenFlipGreen_{tag}_{Guid.NewGuid():N}.znasset");
            _temp.Add(path);
            return path;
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
