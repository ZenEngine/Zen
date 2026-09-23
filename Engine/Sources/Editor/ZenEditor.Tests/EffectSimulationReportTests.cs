using System.Linq;
using Xunit;
using ZenEditor.Effect;
using ZenEditor.Effect.Compile;
using ZenEditor.Effect.Simulate;
using ZenEditor.Mathematics;

namespace ZenEditor.Tests
{
    /// <summary>
    /// effect.simulate の集計と診断(EffectSimulationReport)。入力はランタイムの effect.record が書く JSON と同じ形の合成データ
    /// (GPU 無しで回る)。形の真実は Entry/Private/EffectConsole.cpp の WriteRecording。
    /// </summary>
    public class EffectSimulationReportTests
    {
        private static string Sample(int step, float time, string parts, string channels = "") =>
            $"{{\"instance\":1,\"step\":{step},\"time\":{time.ToString(System.Globalization.CultureInfo.InvariantCulture)},\"parts\":[{parts}],\"channels\":[{channels}]}}";

        private static string Part(int capacity, int alive, int dead, int spawned, int nan, string min, string max) =>
            $"{{\"capacity\":{capacity},\"alive\":{alive},\"dead\":{dead},\"spawned\":{spawned},\"nan\":{nan},\"boundsMin\":{min},\"boundsMax\":{max}}}";

        private static string Json(params string[] samples) => "{\"samples\":[" + string.Join(",", samples) + "]}";

        [Fact]
        public void SumsAndMaximaAcrossSamples()
        {
            string json = Json(
                Sample(0, 0.1f, Part(512, 60, 452, 60, 0, "[-0.1,0,-0.1]", "[0.1,0.2,0.1]")),
                Sample(1, 0.2f, Part(512, 40, 472, 0, 0, "[-0.5,-0.2,-0.4]", "[0.4,0.9,0.3]")));
            EffectSimulationReport report = EffectSimulationReport.Analyze(json, EffectPresets.Sparks(), hasSceneDepth: false);
            Assert.Equal(2, report.Samples);
            EffectSimulatedPart part = Assert.Single(report.Parts);
            Assert.Equal(60, part.MaxAlive);
            Assert.Equal(40, part.FinalAlive);
            Assert.Equal(60, part.TotalSpawned);
            Assert.Equal(new Vector3(-0.5f, -0.2f, -0.4f), part.BoundsMin);
            Assert.Equal(new Vector3(0.4f, 0.9f, 0.3f), part.BoundsMax);
            Assert.False(report.HasErrors);
            Assert.Empty(report.Diagnostics);
        }

        [Fact]
        public void NanIsAnErrorAndBoundsOverflowSuggestsNewBounds()
        {
            string json = Json(Sample(0, 0.1f, Part(512, 10, 502, 10, 3, "[-5,0,0]", "[0.5,4,0.5]")));
            EffectSimulationReport report = EffectSimulationReport.Analyze(json, EffectPresets.Sparks(), hasSceneDepth: false);
            Assert.True(report.HasErrors);
            Assert.Contains(report.Diagnostics, d => d.Severity == EffectDiagnosticSeverity.Error && d.Message.Contains("NaN"));
            EffectDiagnostic bounds = Assert.Single(report.Diagnostics, d => d.Message.Contains("bounds"));
            Assert.Equal(EffectDiagnosticSeverity.Warning, bounds.Severity);
            Assert.Contains("BoundsMin / BoundsMax", bounds.Hint);
        }

        [Fact]
        public void CapacityAndChannelOverflowAreWarnings_UnspawnedChildWithoutLevelIsInfo()
        {
            EffectAsset debris = EffectPresets.Debris();
            debris.BoundsMin = new Vector3(-100f);
            debris.BoundsMax = new Vector3(100f);
            string json = Json(Sample(0, 0.1f,
                Part(256, 256, 0, 20, 0, "[0,0,0]", "[1,1,1]") + "," + Part(512, 0, 512, 0, 0, "null", "null"),
                "{\"written\":300,\"overflow\":44,\"droppedByGeneration\":2}"));
            EffectSimulationReport report = EffectSimulationReport.Analyze(json, debris, hasSceneDepth: false);
            Assert.False(report.HasErrors);
            Assert.Contains(report.Diagnostics, d => d.Severity == EffectDiagnosticSeverity.Warning && d.Message.Contains("容量 256"));
            Assert.Contains(report.Diagnostics, d => d.Severity == EffectDiagnosticSeverity.Warning && d.Message.Contains("Impacts") && d.Message.Contains("44"));
            Assert.Contains(report.Diagnostics, d => d.Severity == EffectDiagnosticSeverity.Info && d.Message.Contains("HitSparks"));
            Assert.Contains(report.Diagnostics, d => d.Severity == EffectDiagnosticSeverity.Info && d.Message.Contains("打ち切り"));
            EffectSimulatedChannel channel = Assert.Single(report.Channels);
            Assert.Equal(300, channel.Written);
        }

        [Fact]
        public void NoSamplesIsAnError()
        {
            EffectSimulationReport report = EffectSimulationReport.Analyze(Json(), EffectPresets.Sparks(), hasSceneDepth: false);
            Assert.True(report.HasErrors);
            Assert.Equal(0, report.Samples);
        }
    }
}
