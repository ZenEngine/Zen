using System.Collections.Generic;
using System.Linq;
using Xunit;
using ZenEditor.Effect;
using ZenEditor.Effect.Compile;
using ZenEditor.Effect.Modules;
using ZenEditor.Effect.Text;

namespace ZenEditor.Tests
{
    /// <summary>
    /// effect.dump / effect.apply のテキスト形(EffectToml。EffectSystem.md §6)。往復で中身が変わらないこと =
    /// 再度書いたテキストが一致し、cook に入る param blob と属性レイアウトがバイト一致すること。
    /// </summary>
    public class EffectTomlTests
    {
        private static readonly EffectModuleLibrary Library = EffectModuleLibrary.Load();

        public static IEnumerable<object[]> Presets() => new[]
        {
            new object[] { "sparks" }, new object[] { "smoke" }, new object[] { "debris" },
        };

        private static EffectAsset Preset(string name) => name switch
        {
            "sparks" => EffectPresets.Sparks(),
            "smoke" => EffectPresets.MovingSmoke(),
            _ => EffectPresets.Debris(),
        };

        [Theory]
        [MemberData(nameof(Presets))]
        public void RoundTrip_PreservesTextAndCookedParams(string preset)
        {
            EffectAsset original = Preset(preset);
            string text = EffectToml.Write(original, Library);
            var diagnostics = new List<EffectDiagnostic>();
            EffectAsset? read = EffectToml.Read(text, diagnostics);
            Assert.True(read != null, string.Join("\n", diagnostics));
            Assert.Equal(text, EffectToml.Write(read!, Library));

            var compiler = new EffectCompiler(Library);
            var options = new EffectCompileOptions { CompileShaders = false };
            EffectCompileResult a = compiler.Compile(original, preset, options);
            EffectCompileResult b = compiler.Compile(read!, preset, options);
            Assert.False(b.Diagnostics.Any(d => d.Severity == EffectDiagnosticSeverity.Error), string.Join("\n", b.Diagnostics));
            Assert.Equal(a.Parts.Count, b.Parts.Count);
            for (int i = 0; i < a.Parts.Count; i++)
            {
                Assert.Equal(a.Parts[i].Plan.ParamBlob, b.Parts[i].Plan.ParamBlob);
                Assert.Equal(a.Parts[i].Source.Text, b.Parts[i].Source.Text);
            }
        }

        [Fact]
        public void Read_ParsesEveryParamForm()
        {
            const string text = """
                bounds_min = [-1.0, -2.0, -3.0]
                bounds_max = [1.0, 2.0, 3.0]
                channels = ["Hits"]

                [[inputs]]
                name = "Strength"
                type = "float"
                default = [0.5]

                [[parts]]
                name = "P"
                capacity = 64

                [[parts.spawn]]
                kind = "burst"
                count = 7

                [[parts.behavior]]
                module = "Zen.Lifetime"
                [parts.behavior.params]
                lifetime = { range = [0.5, 1.5] }

                [[parts.behavior]]
                module = "Zen.InitialColor"
                [parts.behavior.params]
                color = { min = [1.0, 0.0, 0.0, 1.0], max = [1.0, 1.0, 0.0, 1.0] }

                [[parts.behavior]]
                module = "Zen.ScaleAlpha"
                [parts.behavior.params]
                alpha = { input = "Strength", capture = "current" }

                [[parts.behavior]]
                module = "Zen.ColorOverLife"
                [parts.behavior.params]
                color = { ramp = [[0.0, 1.0, 1.0, 1.0, 1.0], [1.0, 0.0, 0.0, 0.0, 0.0]] }

                [[parts.behavior]]
                module = "Zen.CollideDepth"
                [parts.behavior.params]
                hitChannel = { channel = "Hits" }
                """;
            var diagnostics = new List<EffectDiagnostic>();
            EffectAsset? asset = EffectToml.Read(text, diagnostics);
            Assert.True(asset != null, string.Join("\n", diagnostics));
            Assert.Equal(-3f, asset!.BoundsMin.Z);
            Assert.Equal("Hits", Assert.Single(asset.Channels).Name);
            Assert.Equal(0.5f, Assert.Single(asset.Inputs).Default.X);
            EffectPart part = Assert.Single(asset.Parts);
            Assert.Equal(64, part.Capacity);
            EffectSpawner spawner = Assert.Single(part.Spawn);
            Assert.Equal(EffectSpawnerKind.Burst, spawner.Kind);
            Assert.Equal(7, spawner.Count);

            EffectParamValue P(int row) => Assert.Single(part.Behavior[row].Params);
            Assert.Equal(EffectParamSource.RandomRange, P(0).Source);
            Assert.Equal(1.5f, P(0).Max.X);
            Assert.Equal(1f, P(1).Max.Y);
            Assert.Equal(EffectParamSource.Input, P(2).Source);
            Assert.Equal(EffectInputCapture.Current, P(2).Capture);
            Assert.Equal(2, P(3).Stops.Count);
            Assert.Equal("Hits", P(4).Channel);
        }

        [Fact]
        public void Read_ReportsBadSyntaxAndUnknownKinds()
        {
            var diagnostics = new List<EffectDiagnostic>();
            Assert.Null(EffectToml.Read("parts = [[[", diagnostics));
            Assert.Contains(diagnostics, d => d.Severity == EffectDiagnosticSeverity.Error && d.Message.Contains("TOML"));

            diagnostics.Clear();
            Assert.Null(EffectToml.Read("[[parts]]\nname = \"P\"\n[[parts.spawn]]\nkind = \"sometimes\"\n", diagnostics));
            Assert.Contains(diagnostics, d => d.Message.Contains("sometimes"));
        }
    }
}
