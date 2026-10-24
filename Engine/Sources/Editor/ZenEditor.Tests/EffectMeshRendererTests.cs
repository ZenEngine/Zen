using System;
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
    /// Mesh Renderer(EffectSystem.md §3-2 段階 C): 速度向きのメッシュは Velocity を表示に載せる、Part あたり 4 つまで、
    /// product は kind / mesh / drawSlot を運びメッシュを Hard import する、TOML の往復。
    /// </summary>
    public class EffectMeshRendererTests
    {
        private static readonly EffectModuleLibrary Library = EffectModuleLibrary.Load();

        private static EffectRenderer MeshRenderer(AssetId mesh, EffectMeshOrientation orientation = EffectMeshOrientation.Velocity) => new()
        {
            Kind = EffectRendererKind.Mesh,
            Mesh = new HardAssetId<ZenEditor.Core.Assets.StaticMeshAsset>(mesh),
            Orientation = orientation,
            SizeScale = 2f,
        };

        private static (EffectPartPlan? Plan, List<EffectDiagnostic> Diagnostics) Analyze(EffectAsset asset)
        {
            var diagnostics = new List<EffectDiagnostic>();
            EffectPartPlan? plan = EffectPartAnalyzer.Analyze(asset, asset.Parts[0], Library, diagnostics);
            return (plan, diagnostics);
        }

        [Fact]
        public void VelocityOrientedMesh_PutsVelocityOnTheDisplay_WorldDoesNot()
        {
            EffectAsset world = EffectPresets.MovingSmoke();
            world.Parts[0].Renderers.Add(MeshRenderer(AssetId.New(), EffectMeshOrientation.World));
            Assert.False(Analyze(world).Plan!.FindAttribute(EffectStandardAttributes.Velocity)!.IsDisplayed);

            EffectAsset velocity = EffectPresets.MovingSmoke();
            velocity.Parts[0].Renderers.Add(MeshRenderer(AssetId.New()));
            Assert.True(Analyze(velocity).Plan!.FindAttribute(EffectStandardAttributes.Velocity)!.IsDisplayed);
        }

        [Fact]
        public void MoreThanFourMeshRenderers_IsAnError_MissingMeshIsAWarning()
        {
            EffectAsset asset = EffectPresets.MovingSmoke();
            for (int i = 0; i < 5; i++)
            {
                asset.Parts[0].Renderers.Add(MeshRenderer(AssetId.New()));
            }
            (EffectPartPlan? plan, List<EffectDiagnostic> diagnostics) = Analyze(asset);
            Assert.Null(plan);
            Assert.Contains(diagnostics, d => d.Severity == EffectDiagnosticSeverity.Error && d.Code == "ZFX0011");

            asset.Parts[0].Renderers[^1].Enabled = false; // 無効は数えない
            (plan, diagnostics) = Analyze(asset);
            Assert.NotNull(plan);
            Assert.DoesNotContain(diagnostics, d => d.Code == "ZFX0011");

            EffectAsset missing = EffectPresets.MovingSmoke();
            missing.Parts[0].Renderers.Add(new EffectRenderer { Kind = EffectRendererKind.Mesh });
            (plan, diagnostics) = Analyze(missing);
            Assert.NotNull(plan);
            Assert.Contains(diagnostics, d => d.Severity == EffectDiagnosticSeverity.Warning && d.Message.Contains("メッシュがありません"));
        }

        [Fact]
        public void Product_CarriesMeshRenderers_WithDrawSlots_AndImportsTheMesh()
        {
            var compiler = new EffectCompiler(Library);
            if (!compiler.ShaderCompiler.IsAvailable)
            {
                return;
            }
            AssetId meshA = AssetId.New();
            AssetId meshB = AssetId.New();
            EffectAsset asset = EffectPresets.MovingSmoke();
            asset.Parts[0].Renderers.Add(MeshRenderer(meshA));
            asset.Parts[0].Renderers.Add(new EffectRenderer { Kind = EffectRendererKind.Mesh, Enabled = false, Mesh = new HardAssetId<ZenEditor.Core.Assets.StaticMeshAsset>(AssetId.New()) });
            asset.Parts[0].Renderers.Add(MeshRenderer(meshB, EffectMeshOrientation.Camera));
            string output = Path.Combine(Path.GetTempPath(), "ZenEffectMeshTest", "mesh.cooked.znasset");
            EffectCompileResult? result = EffectCooker.CookToFile(
                asset, AssetId.New(), AssetTypeId.Of(typeof(EffectAsset)), "Mesh", output, Library, out string? failure);
            Assert.True(result != null, failure);
            Assert.False(result!.HasErrors, string.Join("\n", result.Diagnostics));

            var writer = EffectCooker.Build(asset, result, new List<AssetFile.BulkChunkData>());
            Assert.Equal(3, writer.Renderers.Count); // Sprite + Mesh + Mesh(無効は落ちる)
            Assert.Equal(0u, writer.Renderers[0].Kind);
            Assert.Equal(1u, writer.Renderers[1].Kind);
            Assert.Equal(meshA, writer.Renderers[1].Mesh);
            Assert.Equal(0u, writer.Renderers[1].DrawSlot);
            Assert.Equal((uint)EffectMeshOrientation.Velocity, writer.Renderers[1].Facing);
            Assert.Equal(2f, writer.Renderers[1].SizeScale);
            Assert.Equal(meshB, writer.Renderers[2].Mesh);
            Assert.Equal(1u, writer.Renderers[2].DrawSlot); // 枠は Part 内で順に
            Assert.Equal((uint)EffectMeshOrientation.Camera, writer.Renderers[2].Facing);

            Assert.True(AssetFile.TryReadHeader(output, out AssetFileHeader header));
            Assert.Equal(new[] { meshA, meshB }.OrderBy(i => i.ToString()), header.Imports.Select(i => i.Id).OrderBy(i => i.ToString()));
            Assert.All(header.Imports, i => Assert.Equal(AssetRefKind.Hard, i.Kind));
        }

        [Fact]
        public void Toml_RoundTripsMeshRenderers()
        {
            AssetId mesh = AssetId.New();
            EffectAsset asset = EffectPresets.MovingSmoke();
            asset.Parts[0].Renderers.Add(MeshRenderer(mesh, EffectMeshOrientation.Camera));
            string text = EffectToml.Write(asset, Library);
            Assert.Contains("kind = \"mesh\"", text);
            Assert.Contains("orientation = \"camera\"", text);
            var diagnostics = new List<EffectDiagnostic>();
            EffectAsset? read = EffectToml.Read(text, diagnostics);
            Assert.True(read != null, string.Join("\n", diagnostics));
            EffectRenderer renderer = read!.Parts[0].Renderers[1];
            Assert.Equal(EffectRendererKind.Mesh, renderer.Kind);
            Assert.Equal(mesh, renderer.Mesh.Value);
            Assert.Equal(EffectMeshOrientation.Camera, renderer.Orientation);
            Assert.Equal(2f, renderer.SizeScale);
            Assert.Equal(text, EffectToml.Write(read, Library));
        }
    }
}
