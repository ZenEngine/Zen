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
    /// Look のマテリアルと SubUV フリップブック(EffectSystem.md §3-2): 表示 SoA に SubUVIndex が載ること、product の欄、
    /// マテリアルが Hard import として宣言されること(ランタイムが Effect と一緒にロードする)、TOML の往復。
    /// </summary>
    public class EffectLookTests
    {
        private static readonly EffectModuleLibrary Library = EffectModuleLibrary.Load();

        private static EffectAsset Flipbook(AssetId material)
        {
            EffectAsset asset = EffectPresets.MovingSmoke();
            EffectPart part = asset.Parts[0];
            part.Look.Material = new HardAssetId<ZenEditor.Material.MaterialAsset>(material);
            part.Look.SubUVColumns = 4;
            part.Look.SubUVRows = 2;
            part.Behavior.Add(EffectPresets.Module("Zen.SubUVAnimation", EffectPresets.Const("frameCount", 8f)));
            return asset;
        }

        [Fact]
        public void SubUVGrid_PutsSubUVIndexOnTheDisplay_OnlyWhenGridIsLargerThanOne()
        {
            var diagnostics = new List<EffectDiagnostic>();
            EffectAsset plain = EffectPresets.MovingSmoke();
            EffectPartPlan? plainPlan = EffectPartAnalyzer.Analyze(plain, plain.Parts[0], Library, diagnostics);
            Assert.False(plainPlan!.FindAttribute(EffectStandardAttributes.SubUVIndex)?.IsDisplayed ?? false);

            EffectAsset flipbook = Flipbook(AssetId.New());
            EffectPartPlan? plan = EffectPartAnalyzer.Analyze(flipbook, flipbook.Parts[0], Library, diagnostics);
            Assert.True(plan != null, string.Join("\n", diagnostics));
            EffectAttributePlan subUv = plan!.FindAttribute(EffectStandardAttributes.SubUVIndex)!;
            Assert.True(subUv.IsDisplayed);
            Assert.Equal(EffectAttributeClass.Display, subUv.Class); // Evaluate だけが書く = 保存しない
        }

        [Fact]
        public void Product_CarriesMaterialAndSubUV_AndDeclaresMaterialAsHardImport()
        {
            var compiler = new EffectCompiler(Library);
            if (!compiler.ShaderCompiler.IsAvailable)
            {
                return;
            }
            AssetId material = AssetId.New();
            EffectAsset asset = Flipbook(material);
            string output = Path.Combine(Path.GetTempPath(), "ZenEffectLookTest", "look.cooked.znasset");
            EffectCompileResult? result = EffectCooker.CookToFile(
                asset, AssetId.New(), AssetTypeId.Of(typeof(EffectAsset)), "Look", output, Library, out string? failure);
            Assert.True(result != null, failure);
            Assert.False(result!.HasErrors, string.Join("\n", result.Diagnostics));

            var bulk = new List<AssetFile.BulkChunkData>();
            var writer = EffectCooker.Build(asset, result, bulk);
            var part = writer.Parts[0];
            Assert.Equal(material, part.Material);
            Assert.Equal(4u, part.SubUVColumns);
            Assert.Equal(2u, part.SubUVRows);
            Assert.Equal((uint)result.Parts[0].Plan.FindAttribute(EffectStandardAttributes.SubUVIndex)!.DisplayOffset, part.DisplaySubUV);

            Assert.True(AssetFile.TryReadHeader(output, out AssetFileHeader header));
            AssetImport import = Assert.Single(header.Imports);
            Assert.Equal(material, import.Id);
            Assert.Equal(AssetRefKind.Hard, import.Kind);
        }

        [Fact]
        public void Toml_RoundTripsMaterialAndSubUV()
        {
            AssetId material = AssetId.New();
            string text = EffectToml.Write(Flipbook(material), Library);
            Assert.Contains("subuv = [4, 2]", text);
            var diagnostics = new List<EffectDiagnostic>();
            EffectAsset? read = EffectToml.Read(text, diagnostics);
            Assert.True(read != null, string.Join("\n", diagnostics));
            Assert.Equal(material, read!.Parts[0].Look.Material.Value);
            Assert.Equal(4, read.Parts[0].Look.SubUVColumns);
            Assert.Equal(2, read.Parts[0].Look.SubUVRows);
            Assert.Equal(text, EffectToml.Write(read, Library));
        }
    }
}
