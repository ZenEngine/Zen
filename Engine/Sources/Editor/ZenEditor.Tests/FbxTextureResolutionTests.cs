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
    }
}
