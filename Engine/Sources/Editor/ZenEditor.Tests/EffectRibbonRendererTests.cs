using System.Collections.Generic;
using System.IO;
using System.Linq;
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
    /// Ribbon Renderer とライティング(EffectSystem.md §3-2): capacity の上限(ZFX0012)、product の kind / lit / uvTiles と
    /// 並べ替えが読む保存属性の位置、TOML の往復。
    /// </summary>
    public class EffectRibbonRendererTests
    {
        private static readonly EffectModuleLibrary Library = EffectModuleLibrary.Load();

        private static EffectRenderer Ribbon() => new() { Kind = EffectRendererKind.Ribbon, SizeScale = 0.5f, RibbonUvTiles = 4f, Lighting = EffectLightingMode.PerPixel };

        [Fact]
        public void RibbonPart_MustFitOneSortGroup()
        {
            EffectAsset asset = EffectPresets.MovingSmoke();
            asset.Parts[0].Renderers.Add(Ribbon());
            asset.Parts[0].Capacity = 4096;
            var diagnostics = new List<EffectDiagnostic>();
            Assert.Null(EffectPartAnalyzer.Analyze(asset, asset.Parts[0], Library, diagnostics));
            Assert.Contains(diagnostics, d => d.Code == "ZFX0012");

            asset.Parts[0].Capacity = EffectLayoutConstants.MaxRibbonCapacity;
            diagnostics.Clear();
            Assert.NotNull(EffectPartAnalyzer.Analyze(asset, asset.Parts[0], Library, diagnostics));
            Assert.DoesNotContain(diagnostics, d => d.Code == "ZFX0012");
        }

        [Fact]
        public void Product_CarriesRibbonAndLit_AndStoredOffsetsForTheSort()
        {
            var compiler = new EffectCompiler(Library);
            if (!compiler.ShaderCompiler.IsAvailable)
            {
                return;
            }
            EffectAsset asset = EffectPresets.MovingSmoke();
            asset.Parts[0].Renderers[0].Lighting = EffectLightingMode.PerParticle;
            asset.Parts[0].Renderers.Add(Ribbon());
            string output = Path.Combine(Path.GetTempPath(), "ZenEffectRibbonTest", "ribbon.cooked.znasset");
            EffectCompileResult? result = EffectCooker.CookToFile(
                asset, AssetId.New(), AssetTypeId.Of(typeof(EffectAsset)), "Ribbon", output, Library, out string? failure);
            Assert.True(result != null, failure);
            Assert.False(result!.HasErrors, string.Join("\n", result.Diagnostics));

            var writer = EffectCooker.Build(asset, result, new List<AssetFile.BulkChunkData>());
            Assert.Equal(1u, writer.Renderers[0].SortByDepth); // Sprite は既定で奥行きソート
            Assert.Equal(0u, writer.Renderers[1].SortByDepth); // Ribbon は帯の順(ソートしない)
            Assert.Equal(1u, writer.Renderers[0].Lit); // PerParticle
            Assert.Equal(2u, writer.Renderers[1].Lit); // PerPixel
            Assert.Equal((uint)result.Parts[0].Plan.FindAttribute(EffectStandardAttributes.LitColor)!.DisplayOffset, writer.Parts[0].DisplayLitColor);
            Assert.Equal(2u, writer.Renderers[1].Kind);
            Assert.Equal(4f, writer.Renderers[1].UvTiles);
            Assert.Equal(0.5f, writer.Renderers[1].SizeScale);
            EffectPartPlan plan = result.Parts[0].Plan;
            Assert.Equal((uint)plan.FindAttribute(EffectStandardAttributes.UniqueId)!.StoredOffset, writer.Parts[0].StoredUniqueId);
            Assert.Equal(0xFFFFFFFFu, writer.Parts[0].StoredRibbonId); // RibbonId を書く module が無い = 全部 1 本
        }

        [Fact]
        public void Toml_RoundTripsRibbonAndLit()
        {
            EffectAsset asset = EffectPresets.MovingSmoke();
            asset.Parts[0].Renderers[0].Lighting = EffectLightingMode.PerParticle;
            asset.Parts[0].Renderers.Add(Ribbon());
            string text = EffectToml.Write(asset, Library);
            Assert.Contains("kind = \"ribbon\"", text);
            Assert.Contains("lighting = \"per_particle\"", text);
            Assert.Contains("lighting = \"per_pixel\"", text);
            Assert.Contains("uv_tiles = 4.0", text);
            var diagnostics = new List<EffectDiagnostic>();
            EffectAsset? read = EffectToml.Read(text, diagnostics);
            Assert.True(read != null, string.Join("\n", diagnostics));
            Assert.Equal(EffectLightingMode.PerParticle, read!.Parts[0].Renderers[0].Lighting);
            EffectRenderer ribbon = read.Parts[0].Renderers[1];
            Assert.Equal(EffectRendererKind.Ribbon, ribbon.Kind);
            Assert.Equal(EffectLightingMode.PerPixel, ribbon.Lighting);
            Assert.DoesNotContain("sort = ", text); // 既定(ソートする)は書かない

            // 奥行きソートを切った Sprite は sort = false として往復する。
            EffectAsset copy = EffectToml.Read(text, diagnostics)!;
            copy.Parts[0].Renderers[0].SortByDepth = false;
            string unsorted = EffectToml.Write(copy, Library);
            Assert.Contains("sort = false", unsorted);
            EffectAsset? again = EffectToml.Read(unsorted, diagnostics);
            Assert.False(again!.Parts[0].Renderers[0].SortByDepth);
            Assert.Equal(4f, ribbon.RibbonUvTiles);
            Assert.Equal(text, EffectToml.Write(read, Library));
        }
    }
}
