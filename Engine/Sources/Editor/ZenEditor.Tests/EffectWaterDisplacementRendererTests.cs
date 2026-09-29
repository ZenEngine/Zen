using System.Collections.Generic;
using System.IO;
using Xunit;
using ZenEditor.Core.Assets;
using ZenEditor.Effect;
using ZenEditor.Effect.Compile;
using ZenEditor.Effect.Cook;
using ZenEditor.Effect.Modules;
using ZenEditor.Effect.Text;

namespace ZenEditor.Tests
{
    /// <summary>
    /// 水面変位 Renderer(River.md §11): product の欄の流用(Facing = 形・UvTiles = 振幅・マテリアル / ソートなし)と TOML の往復。
    /// </summary>
    public class EffectWaterDisplacementRendererTests
    {
        private static readonly EffectModuleLibrary Library = EffectModuleLibrary.Load();

        private static EffectRenderer Water() => new()
        {
            Kind = EffectRendererKind.WaterDisplacement,
            WaterProfile = EffectWaterProfile.Ring,
            WaterAmplitude = -0.08f,
            WaterFoam = 0.6f,
            SizeScale = 2f,
        };

        [Fact]
        public void Product_ReusesFacingAndUvTiles_WithoutMaterialOrSort()
        {
            var compiler = new EffectCompiler(Library);
            if (!compiler.ShaderCompiler.IsAvailable)
            {
                return;
            }
            EffectAsset asset = EffectPresets.MovingSmoke();
            EffectRenderer water = Water();
            water.Material = new HardAssetId<ZenEditor.Material.MaterialAsset>(AssetId.New()); // 使わない = 産物に出ない
            asset.Parts[0].Renderers.Add(water);
            string output = Path.Combine(Path.GetTempPath(), "ZenEffectWaterTest", "water.cooked.znasset");
            EffectCompileResult? result = EffectCooker.CookToFile(
                asset, AssetId.New(), AssetTypeId.Of(typeof(EffectAsset)), "Water", output, Library, out string? failure);
            Assert.True(result != null, failure);
            Assert.False(result!.HasErrors, string.Join("\n", result.Diagnostics));

            var writer = EffectCooker.Build(asset, result, new List<AssetFile.BulkChunkData>());
            Assert.Equal(3u, writer.Renderers[1].Kind);
            Assert.Equal((uint)EffectWaterProfile.Ring, writer.Renderers[1].Facing);
            Assert.Equal(-0.08f, writer.Renderers[1].UvTiles);
            Assert.Equal(0.6f, writer.Renderers[1].WaterFoam);
            Assert.Equal(0f, writer.Renderers[0].WaterFoam); // 他の Kind は 0
            Assert.Equal(2f, writer.Renderers[1].SizeScale);
            Assert.Equal(0u, writer.Renderers[1].SortByDepth);
            Assert.False(writer.Renderers[1].Material.IsValid);
            Assert.DoesNotContain(water.Material.Value, EffectCooker.HardImports(result));
        }

        [Fact]
        public void Toml_RoundTripsWaterDisplacement()
        {
            EffectAsset asset = EffectPresets.MovingSmoke();
            asset.Parts[0].Renderers.Add(Water());
            string text = EffectToml.Write(asset, Library);
            Assert.Contains("kind = \"water\"", text);
            Assert.Contains("profile = \"ring\"", text);
            var diagnostics = new List<EffectDiagnostic>();
            EffectAsset? read = EffectToml.Read(text, diagnostics);
            Assert.True(read != null, string.Join("\n", diagnostics));
            EffectRenderer water = read!.Parts[0].Renderers[1];
            Assert.Equal(EffectRendererKind.WaterDisplacement, water.Kind);
            Assert.Equal(EffectWaterProfile.Ring, water.WaterProfile);
            Assert.Equal(-0.08f, water.WaterAmplitude, 5);
            Assert.Equal(0.6f, water.WaterFoam, 5);
            Assert.Contains("foam = 0.6", text);
            Assert.Equal(text, EffectToml.Write(read, Library));
        }
    }
}
