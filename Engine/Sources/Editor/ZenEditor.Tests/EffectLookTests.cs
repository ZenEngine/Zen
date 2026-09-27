using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using Xunit;
using ZenEditor.Core.Assets;
using ZenEditor.Effect;
using ZenEditor.Effect.Compile;
using ZenEditor.Effect.Cook;
using ZenEditor.Effect.Editing;
using ZenEditor.Effect.Modules;
using ZenEditor.Effect.Text;

namespace ZenEditor.Tests
{
    /// <summary>
    /// Look 欄 = Renderer の配列(EffectSystem.md §3-2): Part が粒とシミュレーションを持ち、Renderer は読んで描くだけ。
    /// 複数の Sprite で表示属性の和・product の renderers・マテリアルの Hard import・TOML の往復と旧形式の読み・
    /// Document の追加 / 削除 / 並べ替え(最後の 1 つは消えない)。
    /// </summary>
    public class EffectLookTests
    {
        private static readonly EffectModuleLibrary Library = EffectModuleLibrary.Load();

        private static EffectAsset Flipbook(AssetId material)
        {
            EffectAsset asset = EffectPresets.MovingSmoke();
            EffectPart part = asset.Parts[0];
            EffectRenderer sprite = part.Renderers[0];
            sprite.Material = new HardAssetId<ZenEditor.Material.MaterialAsset>(material);
            sprite.SubUVColumns = 4;
            sprite.SubUVRows = 2;
            part.Behavior.Add(EffectPresets.Module("Zen.SubUVAnimation", EffectPresets.Const("frameCount", 8f)));
            return asset;
        }

        /// <summary>煙に「大きな光芒」の Sprite をもう 1 つ足す(同じ粒を 2 通りに描く)。</summary>
        private static EffectRenderer AddGlow(EffectPart part, AssetId material = default)
        {
            var glow = new EffectRenderer { Facing = EffectSpriteFacing.Velocity, SizeScale = 3f, SoftFade = 0f };
            if (material.IsValid)
            {
                glow.Material = new HardAssetId<ZenEditor.Material.MaterialAsset>(material);
            }
            part.Renderers.Add(glow);
            return glow;
        }

        private static EffectPartPlan Plan(EffectAsset asset)
        {
            var diagnostics = new List<EffectDiagnostic>();
            EffectPartPlan? plan = EffectPartAnalyzer.Analyze(asset, asset.Parts[0], Library, diagnostics);
            Assert.True(plan != null, string.Join("\n", diagnostics));
            return plan!;
        }

        [Fact]
        public void SubUVGrid_PutsSubUVIndexOnTheDisplay_OnlyWhenGridIsLargerThanOne()
        {
            EffectAsset plain = EffectPresets.MovingSmoke();
            Assert.False(Plan(plain).FindAttribute(EffectStandardAttributes.SubUVIndex)?.IsDisplayed ?? false);

            EffectAttributePlan subUv = Plan(Flipbook(AssetId.New())).FindAttribute(EffectStandardAttributes.SubUVIndex)!;
            Assert.True(subUv.IsDisplayed);
            Assert.Equal(EffectAttributeClass.Display, subUv.Class); // Evaluate だけが書く = 保存しない
        }

        [Fact]
        public void SeveralRenderers_ShareOneSimulation_DisplayIsTheUnionOfTheirNeeds()
        {
            EffectAsset one = EffectPresets.MovingSmoke();
            EffectPartPlan single = Plan(one);
            Assert.False(single.FindAttribute(EffectStandardAttributes.Velocity)!.IsDisplayed); // カメラ正対だけ = 速度は表示に載らない

            EffectAsset two = EffectPresets.MovingSmoke();
            AddGlow(two.Parts[0]);
            EffectPartPlan shared = Plan(two);
            // 粒のバッファ(保存属性・容量・カーネルの元)は同じ = Renderer を足してもシミュレーションは増えない。
            Assert.Equal(single.ParticleBufferBytes, shared.ParticleBufferBytes);
            Assert.Equal(single.Capacity, shared.Capacity);
            Assert.Equal(single.Modules.Count, shared.Modules.Count);
            // 表示は和: 速度方向の Sprite が 1 つでもあれば Velocity が表示に載る。
            Assert.True(shared.FindAttribute(EffectStandardAttributes.Velocity)!.IsDisplayed);

            // 無効な Renderer の要求は数えない。
            two.Parts[0].Renderers[1].Enabled = false;
            Assert.False(Plan(two).FindAttribute(EffectStandardAttributes.Velocity)!.IsDisplayed);
        }

        [Fact]
        public void LegacyLook_BecomesTheOnlyRenderer_AndPartsAlwaysHaveOne()
        {
            var asset = new EffectAsset();
            var part = new EffectPart { Name = "Old" };
            Assert.Single(part.Renderers); // 新しい Part は既定の Sprite 1 つ
            part.Look = new EffectRenderer { Facing = EffectSpriteFacing.Velocity, SoftFade = 0.5f }; // 旧形式の読み込み結果を模す
            asset.Parts.Add(part);
            asset.EnsureShape();
            EffectRenderer only = Assert.Single(part.Renderers);
            Assert.Equal(EffectSpriteFacing.Velocity, only.Facing);
            Assert.Equal(0.5f, only.SoftFade);
            Assert.Null(part.Look);

            part.Renderers.Clear();
            asset.EnsureShape();
            Assert.Single(part.Renderers); // 空にはならない(描かないなら無効にする)
        }

        [Fact]
        public void Product_CarriesRenderersInOrder_AndDeclaresEveryMaterialAsHardImport()
        {
            var compiler = new EffectCompiler(Library);
            if (!compiler.ShaderCompiler.IsAvailable)
            {
                return;
            }
            AssetId material = AssetId.New();
            AssetId glowMaterial = AssetId.New();
            EffectAsset asset = Flipbook(material);
            AddGlow(asset.Parts[0], glowMaterial);
            asset.Parts[0].Renderers.Add(new EffectRenderer { Enabled = false, Material = new HardAssetId<ZenEditor.Material.MaterialAsset>(AssetId.New()) });
            string output = Path.Combine(Path.GetTempPath(), "ZenEffectLookTest", "look.cooked.znasset");
            EffectCompileResult? result = EffectCooker.CookToFile(
                asset, AssetId.New(), AssetTypeId.Of(typeof(EffectAsset)), "Look", output, Library, out string? failure);
            Assert.True(result != null, failure);
            Assert.False(result!.HasErrors, string.Join("\n", result.Diagnostics));

            var bulk = new List<AssetFile.BulkChunkData>();
            var writer = EffectCooker.Build(asset, result, bulk);
            Assert.Single(writer.Parts); // Renderer を足しても Part は 1 つ
            Assert.Equal((uint)result.Parts[0].Plan.FindAttribute(EffectStandardAttributes.SubUVIndex)!.DisplayOffset, writer.Parts[0].DisplaySubUV);
            Assert.Equal(2, writer.Renderers.Count); // 無効な Renderer は落ちる
            Assert.All(writer.Renderers, r => Assert.Equal(0u, r.Part));
            Assert.Equal(material, writer.Renderers[0].Material);
            Assert.Equal(4u, writer.Renderers[0].SubUVColumns);
            Assert.Equal(2u, writer.Renderers[0].SubUVRows);
            Assert.Equal(0u, writer.Renderers[0].Facing);
            Assert.Equal(glowMaterial, writer.Renderers[1].Material);
            Assert.Equal(1u, writer.Renderers[1].Facing);
            Assert.Equal(3f, writer.Renderers[1].SizeScale);

            Assert.True(AssetFile.TryReadHeader(output, out AssetFileHeader header));
            Assert.Equal(2, header.Imports.Count);
            Assert.All(header.Imports, i => Assert.Equal(AssetRefKind.Hard, i.Kind));
            Assert.Equal(new[] { material, glowMaterial }.OrderBy(i => i.ToString()), header.Imports.Select(i => i.Id).OrderBy(i => i.ToString()));
        }

        [Fact]
        public void Toml_RoundTripsRenderers_AndReadsTheLegacyLookTable()
        {
            AssetId material = AssetId.New();
            EffectAsset asset = Flipbook(material);
            EffectRenderer glow = AddGlow(asset.Parts[0]);
            glow.Enabled = false;
            string text = EffectToml.Write(asset, Library);
            Assert.Contains("[[parts.renderers]]", text);
            Assert.Contains("subuv = [4, 2]", text);
            Assert.Contains("size_scale = 3.0", text);
            var diagnostics = new List<EffectDiagnostic>();
            EffectAsset? read = EffectToml.Read(text, diagnostics);
            Assert.True(read != null, string.Join("\n", diagnostics));
            List<EffectRenderer> renderers = read!.Parts[0].Renderers;
            Assert.Equal(2, renderers.Count);
            Assert.Equal(material, renderers[0].Material.Value);
            Assert.Equal(4, renderers[0].SubUVColumns);
            Assert.Equal(2, renderers[0].SubUVRows);
            Assert.Equal(glow.Id, renderers[1].Id);
            Assert.False(renderers[1].Enabled);
            Assert.Equal(EffectSpriteFacing.Velocity, renderers[1].Facing);
            Assert.Equal(3f, renderers[1].SizeScale);
            Assert.Equal(text, EffectToml.Write(read, Library));

            // 旧形式: [parts.look] → Renderer 1 つ。
            const string legacy = "[[parts]]\nname = \"Old\"\n[parts.look]\nfacing = \"velocity\"\nsoft_fade = 0.5\nsubuv = [2, 2]\n";
            diagnostics.Clear();
            EffectAsset? old = EffectToml.Read(legacy, diagnostics);
            Assert.True(old != null, string.Join("\n", diagnostics));
            EffectRenderer only = Assert.Single(old!.Parts[0].Renderers);
            Assert.Equal(EffectSpriteFacing.Velocity, only.Facing);
            Assert.Equal(0.5f, only.SoftFade);
            Assert.Equal(2, only.SubUVColumns);
        }

        [Fact]
        public void Document_AddsMovesAndRemovesRenderers_KeepingTheLast()
        {
            var doc = new EffectDocument(EffectPresets.MovingSmoke(), Library);
            var edits = new List<EffectEdit>();
            doc.EditCommitted += edits.Add;
            EffectPart part = doc.Asset.Parts[0];
            Guid first = part.Renderers[0].Id;

            EffectRenderer added = doc.AddRenderer(part.Id, EffectRendererKind.Sprite);
            Assert.Equal(2, part.Renderers.Count);
            Assert.Same(added, part.Renderers[1]);

            doc.MoveRenderer(part.Id, added.Id, -1); // 並び = 描画順
            Assert.Equal(added.Id, part.Renderers[0].Id);
            doc.MoveRenderer(part.Id, added.Id, -1); // 端 = 何もしない(記録もしない)
            Assert.Equal(2, edits.Count);

            doc.EditRenderer(part.Id, added.Id, r => r.SizeScale = 2f);
            Assert.Equal(2f, doc.FindRenderer(part.Id, added.Id)!.SizeScale);

            doc.RemoveRenderer(part.Id, added.Id);
            Assert.Equal(first, Assert.Single(part.Renderers).Id);
            doc.RemoveRenderer(part.Id, first); // 最後の 1 つは消えない
            Assert.Single(part.Renderers);
            Assert.Equal(4, edits.Count);

            doc.Restore(edits[^1].Before); // 削除を戻す
            Assert.Equal(2, doc.Asset.Parts[0].Renderers.Count);
        }
    }
}
