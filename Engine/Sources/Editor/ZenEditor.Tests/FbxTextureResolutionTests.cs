using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Threading.Tasks;
using Microsoft.Extensions.DependencyInjection;
using Xunit;
using ZenEditor.CLI;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.Material;
using ZenEditor.Material.Model;
using ZenEditor.Material.Model.Nodes;
using ZenEditor.Primitives;

namespace ZenEditor.Tests
{
    /// <summary>
    /// FBX のテクスチャ参照の解決(SceneAssetPipeline.ResolveTextureAsync)。FBX は DCC の都合で .dds 等の
    /// 非対応形式を参照しがちで、隣に変換済みの .tga を置いて拾わせるのが取り込みの手順になっている。
    /// </summary>
    public sealed class FbxTextureResolutionTests : IDisposable
    {
        private readonly string _root = Path.Combine(Path.GetTempPath(), "ZenFbxTexRes_" + Guid.NewGuid().ToString("N"));
        private string Content => Path.Combine(_root, "Content");
        private string Source => Path.Combine(_root, "Source");

        public FbxTextureResolutionTests()
        {
            Directory.CreateDirectory(Content);
            Directory.CreateDirectory(Path.Combine(Source, "Textures"));
        }

        public void Dispose()
        {
            try { Directory.Delete(_root, recursive: true); } catch { /* best effort */ }
        }

        /// <summary>2×2 の 24bit 非圧縮 TGA。</summary>
        private static byte[] TinyTga()
        {
            var bytes = new List<byte> { 0, 0, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2, 0, 2, 0, 24, 0 };
            for (int i = 0; i < 4; i++)
            {
                bytes.AddRange(new byte[] { 40, 80, 160 });
            }
            return bytes.ToArray();
        }

        [Fact]
        public async Task DdsReference_WithConvertedTgaNextToIt_ImportsTheTga()
        {
            // 参照先の .dds も実在する(変換元を残したまま隣に .tga を置いた状態)。
            File.WriteAllBytes(Path.Combine(Source, "Textures", "Wall_BaseColor.dds"), new byte[] { (byte)'D', (byte)'D', (byte)'S', (byte)' ', 0 });
            File.WriteAllBytes(Path.Combine(Source, "Textures", "Wall_BaseColor.tga"), TinyTga());

            using ServiceProvider services = CliComposition.Build(
                new List<PathPair> { new() { RootPath = "/Game", ContentPath = Content } }, Array.Empty<ZenEditor.Core.Modules.IModule>());
            var warnings = new List<string>();
            services.GetRequiredService<ILogService>().Added += e =>
            {
                if (e.Level >= LogLevel.Warning)
                {
                    warnings.Add(e.Message);
                }
            };
            var content = services.GetRequiredService<IContentStore>();
            await content.ScanAsync();
            Assert.True(content.TryCreateFolder("/Game", "Scene", out string folder));

            string temp = Path.Combine(_root, "ToolOutput");
            Directory.CreateDirectory(temp);
            using var outcome = new SceneImportOutcome
            {
                Manifest = new FbxSceneManifest
                {
                    Materials =
                    {
                        new FbxSceneMaterial
                        {
                            Name = "Wall",
                            AlbedoTexture = "C:/Authoring/Machine/Textures/Wall_BaseColor.dds", // オーサリング時の絶対パス(無効)
                            AlbedoTextureRelative = "Textures\\Wall_BaseColor.dds",
                        },
                    },
                },
                AdoptedAssets = new Dictionary<string, string>(),
                TempDirectory = temp,
            };
            await services.GetRequiredService<ISceneAssetPipeline>()
                .ComposeAsync(outcome, Path.Combine(Source, "Scene.fbx"), folder, progress: null);

            Assert.Empty(warnings);
            var registry = services.GetRequiredService<IAssetRegistry>();
            Assert.True(registry.TryGetAsset(folder + "/Wall_BaseColor.znasset", out AssetRecord texture));
            Assert.True(new ContentMount(new List<PathPair> { new() { RootPath = "/Game", ContentPath = Content } })
                .TryResolve(folder + "/M_Wall.znasset", out string materialReal));
            var material = Assert.IsType<MaterialAsset>(services.GetRequiredService<AssetSerializer>().Read(materialReal));
            TextureSampleNode albedo = Assert.Single(material.ToGraph().Nodes.OfType<TextureSampleNode>());
            Assert.Equal(texture.AssetId, albedo.Texture.Value);
        }

        /// <summary>1bit グレースケールの PNG(全面 1 = 白)。Sponza の Metallic_metallic.png と同じ形式。</summary>
        private static byte[] OneBitWhitePng(int width, int height)
        {
            int stride = (width + 7) / 8;
            var raw = new List<byte>();
            for (int y = 0; y < height; y++)
            {
                raw.Add(0);
                for (int i = 0; i < stride; i++)
                {
                    raw.Add(0xFF);
                }
            }
            using var deflated = new MemoryStream();
            using (var zlib = new System.IO.Compression.ZLibStream(deflated, System.IO.Compression.CompressionLevel.Fastest, leaveOpen: true))
            {
                zlib.Write(raw.ToArray(), 0, raw.Count);
            }
            static byte[] Chunk(string type, byte[] data)
            {
                var chunk = new List<byte> { (byte)(data.Length >> 24), (byte)(data.Length >> 16), (byte)(data.Length >> 8), (byte)data.Length };
                foreach (char c in type)
                {
                    chunk.Add((byte)c);
                }
                chunk.AddRange(data);
                chunk.AddRange(new byte[4]);
                return chunk.ToArray();
            }
            var ihdr = new byte[] { 0, 0, 0, (byte)width, 0, 0, 0, (byte)height, 1, 0, 0, 0, 0 };
            var png = new List<byte> { 0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A };
            png.AddRange(Chunk("IHDR", ihdr));
            png.AddRange(Chunk("IDAT", deflated.ToArray()));
            png.AddRange(Chunk("IEND", Array.Empty<byte>()));
            return png.ToArray();
        }

        [Fact]
        public async Task OpacityMap_MakesAMaskedTwoSidedMaterial_AndOneBitPngsImport()
        {
            File.WriteAllBytes(Path.Combine(Source, "Textures", "Leaf_Albedo.tga"), TinyTga());
            File.WriteAllBytes(Path.Combine(Source, "Textures", "Leaf_Opacity.tga"), TinyTga());
            File.WriteAllBytes(Path.Combine(Source, "Textures", "Metal_metallic.png"), OneBitWhitePng(10, 2));
            File.WriteAllBytes(Path.Combine(Source, "Textures", "Fence_Albedo.tga"), TinyTga());

            using ServiceProvider services = CliComposition.Build(
                new List<PathPair> { new() { RootPath = "/Game", ContentPath = Content } }, Array.Empty<ZenEditor.Core.Modules.IModule>());
            var warnings = new List<string>();
            services.GetRequiredService<ILogService>().Added += e =>
            {
                if (e.Level >= LogLevel.Warning)
                {
                    warnings.Add(e.Message);
                }
            };
            var content = services.GetRequiredService<IContentStore>();
            await content.ScanAsync();
            Assert.True(content.TryCreateFolder("/Game", "Scene", out string folder));
            string temp = Path.Combine(_root, "ToolOutput");
            Directory.CreateDirectory(temp);
            using var outcome = new SceneImportOutcome
            {
                Manifest = new FbxSceneManifest
                {
                    Materials =
                    {
                        new FbxSceneMaterial
                        {
                            Name = "Leaf",
                            AlbedoTextureRelative = "Textures\\Leaf_Albedo.tga",
                            OpacityTextureRelative = "Textures\\Leaf_Opacity.tga",
                            MetallicTextureRelative = "Textures\\Metal_metallic.png",
                        },
                        new FbxSceneMaterial { Name = "Stone", AlbedoTextureRelative = "Textures\\Leaf_Albedo.tga" },
                        new FbxSceneMaterial
                        {
                            // 透過スロットが albedo と同じ画像(アルファで切り抜く書き出し)。
                            Name = "Fence",
                            AlbedoTextureRelative = "Textures\\Fence_Albedo.tga",
                            OpacityTextureRelative = "Textures\\Fence_Albedo.tga",
                        },
                    },
                },
                AdoptedAssets = new Dictionary<string, string>(),
                TempDirectory = temp,
            };
            await services.GetRequiredService<ISceneAssetPipeline>()
                .ComposeAsync(outcome, Path.Combine(Source, "Scene.fbx"), folder, progress: null);

            Assert.Empty(warnings); // 1bit PNG の取り込み失敗(以前は "texture import failed")が無い
            var mount = new ContentMount(new List<PathPair> { new() { RootPath = "/Game", ContentPath = Content } });
            var serializer = services.GetRequiredService<AssetSerializer>();
            MaterialGraph Graph(string name)
            {
                Assert.True(mount.TryResolve($"{folder}/{name}.znasset", out string real));
                return Assert.IsType<MaterialAsset>(serializer.Read(real)).ToGraph();
            }

            MaterialGraph leaf = Graph("M_Leaf");
            Assert.Equal(MaterialBlendMode.Masked, leaf.Output.BlendMode);
            Assert.True(leaf.Output.TwoSided);
            MaterialConnection mask = Assert.Single(leaf.Connections, c => ReferenceEquals(c.To, leaf.Output.OpacityMask));
            Assert.Equal("R", mask.From.Name);
            Assert.Equal(0.5f, leaf.Output.OpacityMaskClipValue);
            Assert.Contains(leaf.Nodes.OfType<TextureSampleNode>(), n => n.ParameterName == "Metallic" && n.Texture.Value.IsValid);
            Texture2DAsset Texture(string name)
            {
                Assert.True(mount.TryResolve($"{folder}/{name}.znasset", out string real));
                return Assert.IsType<Texture2DAsset>(serializer.Read(real));
            }
            Assert.Equal(TextureCompression.Grayscale, Texture("Leaf_Opacity").Compression); // 単チャンネルのマスク = BC4 linear
            Assert.Equal(TextureCompression.BaseColor, Texture("Leaf_Albedo").Compression);

            MaterialGraph stone = Graph("M_Stone"); // マスクの無いマテリアルは従来どおり不透明・片面
            Assert.Equal(MaterialBlendMode.Opaque, stone.Output.BlendMode);
            Assert.False(stone.Output.TwoSided);

            // albedo と同じ画像の透過スロット: albedo の A をマスクにし、albedo の役割(sRGB の BaseColor)は変えない。
            MaterialGraph fence = Graph("M_Fence");
            Assert.Equal(MaterialBlendMode.Masked, fence.Output.BlendMode);
            TextureSampleNode fenceSample = Assert.Single(fence.Nodes.OfType<TextureSampleNode>());
            MaterialConnection fenceMask = Assert.Single(fence.Connections, c => ReferenceEquals(c.To, fence.Output.OpacityMask));
            Assert.Same(fenceSample, fenceMask.From.Owner);
            Assert.Equal("A", fenceMask.From.Name);
            Assert.Equal(TextureCompression.BaseColor, Texture("Fence_Albedo").Compression);
        }
    }
}
