using System.Collections.Generic;
using System.Linq;
using Xunit;
using ZenEditor.Effect;
using ZenEditor.Effect.Compile;
using ZenEditor.Effect.Modules;
using ZenEditor.Effect.Text;
using ZenEditor.Mathematics;

namespace ZenEditor.Tests
{
    /// <summary>
    /// 色の見せ方(EffectSystem.md §2-5): モジュールのパラメータの <c>[LinearColor]</c> 印と、Effect の Input の Display。
    /// 値・生成コードは変わらず、エディタの部品だけが変わる。
    /// </summary>
    public class EffectColorDisplayTests
    {
        private const string ModuleHeader = "[EffectModule(\"Test.Color\")]\n[Menu(\"Init/Test\")]\n[Writes(\"Color\")]\nstruct TestColor : IInitModule\n{\n";

        private static EffectModuleSource? Parse(string paramLine, List<EffectDiagnostic> diagnostics) =>
            EffectModuleParser.Parse(ModuleHeader + "    " + paramLine + "\n    void init(inout TestColor_View p, InitContext ctx) { p.Color = float4(1, 1, 1, 1); }\n};\n",
                "Test.slang", diagnostics);

        [Fact]
        public void LinearColorMark_IsReadBeforeOrAfterParam_AndDefaultStillParses()
        {
            var diagnostics = new List<EffectDiagnostic>();
            EffectModuleParam after = Parse("[Param] [LinearColor] float4 tint = float4(4.0, 2.0, 1.0, 1.0);", diagnostics)!.Params.Single();
            EffectModuleParam before = Parse("[LinearColor] [Param] float3 tint;", diagnostics)!.Params.Single();
            EffectModuleParam plain = Parse("[Param] float4 tint;", diagnostics)!.Params.Single();
            Assert.DoesNotContain(diagnostics, d => d.Severity == EffectDiagnosticSeverity.Error);
            Assert.Equal(EffectValueDisplay.LinearColor, after.Display);
            Assert.Equal(new Vector4(4f, 2f, 1f, 1f), after.Default);
            Assert.Equal(EffectValueDisplay.LinearColor, before.Display);
            Assert.Equal(EffectValueDisplay.Value, plain.Display);
        }

        [Fact]
        public void UnknownMark_WrongType_AndDuplicateMark_AreErrors()
        {
            var diagnostics = new List<EffectDiagnostic>();
            Parse("[Param] [HdrColor] float4 tint;", diagnostics);
            Assert.Contains(diagnostics, d => d.Severity == EffectDiagnosticSeverity.Error && d.Message.Contains("[HdrColor]"));
            diagnostics.Clear();
            Parse("[Param] [LinearColor] float tint;", diagnostics);
            Assert.Contains(diagnostics, d => d.Severity == EffectDiagnosticSeverity.Error && d.Message.Contains("float3 / float4"));
            diagnostics.Clear();
            Parse("[Param] [LinearColor] [LinearColor] float4 tint;", diagnostics);
            Assert.Contains(diagnostics, d => d.Severity == EffectDiagnosticSeverity.Error && d.Message.Contains("重なって"));
        }

        [Fact]
        public void StandardInitialColor_IsALinearColor()
        {
            Assert.True(EffectModuleLibrary.Load().TryGet("Zen.InitialColor", out EffectModuleSource source));
            Assert.Equal(EffectValueDisplay.LinearColor, source.FindParam("color")!.Display);
        }

        [Fact]
        public void InputDisplay_RoundTripsThroughToml_AndWarnsOnNonVectorTypes()
        {
            EffectAsset asset = EffectPresets.MovingSmoke();
            asset.Inputs.Add(new EffectInput { Name = "Tint", Type = EffectValueType.Float4, Default = new Vector4(2f, 1f, 0.5f, 1f), Display = EffectValueDisplay.LinearColor });
            string text = EffectToml.Write(asset);
            Assert.Contains("display = \"linear_color\"", text);
            var diagnostics = new List<EffectDiagnostic>();
            EffectAsset? read = EffectToml.Read(text, diagnostics);
            Assert.True(read != null, string.Join("\n", diagnostics));
            Assert.Equal(EffectValueDisplay.LinearColor, read!.Inputs.Single(i => i.Name == "Tint").Display);
            Assert.Equal(EffectValueDisplay.Value, read.Inputs.Single(i => i.Name == "Strength").Display);
            Assert.Equal(text, EffectToml.Write(read));

            asset.Inputs.Single(i => i.Name == "Strength").Display = EffectValueDisplay.LinearColor; // float には色は付けられない
            EffectCompileResult result = new EffectCompiler(EffectModuleLibrary.Load()).Compile(asset, "X", new EffectCompileOptions { CompileShaders = false });
            Assert.Contains(result.Diagnostics, d => d.Severity == EffectDiagnosticSeverity.Warning && d.Message.Contains("色表示"));
        }
    }
}
