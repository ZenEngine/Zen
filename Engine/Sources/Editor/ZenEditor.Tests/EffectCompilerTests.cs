using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using Xunit;
using ZenEditor.Core.Assets;
using ZenEditor.Effect;
using ZenEditor.Effect.Compile;
using ZenEditor.Effect.Modules;
using ZenEditor.Mathematics;

namespace ZenEditor.Tests
{
    /// <summary>
    /// エフェクト E0(Docs/Design/EffectSystem.md §9): モジュール見出しの読み取り、属性の分類とレイアウト、コード生成、
    /// 実コンパイル(Zen-ShaderCompiler があるとき)と機械検査、診断のモジュールファイルへの書き戻し。
    /// </summary>
    public class EffectCompilerTests
    {
        private static EffectModuleLibrary Library() => EffectModuleLibrary.Load();

        private static EffectPartPlan Plan(EffectAsset asset, EffectModuleLibrary? library = null)
        {
            var diagnostics = new List<EffectDiagnostic>();
            EffectPartPlan? plan = EffectPartAnalyzer.Analyze(asset, asset.Parts[0], library ?? Library(), diagnostics);
            Assert.True(plan != null, string.Join("\n", diagnostics));
            Assert.DoesNotContain(diagnostics, d => d.Severity == EffectDiagnosticSeverity.Error);
            return plan!;
        }

        private static EffectAttributeClass ClassOf(EffectPartPlan plan, string name) =>
            Assert.IsType<EffectAttributePlan>(plan.FindAttribute(name)).Class;

        // ---- モジュールの読み取り ----

        [Fact]
        public void StandardModules_ParseWithoutErrors()
        {
            EffectModuleLibrary library = Library();
            Assert.Empty(library.Diagnostics);
            Assert.True(library.TryGet("Zen.Gravity", out EffectModuleSource gravity));
            Assert.Equal(EffectStage.Update, gravity.Stage);
            Assert.Equal(new[] { "Velocity" }, gravity.Writes);
            EffectModuleParam acceleration = Assert.Single(gravity.Params);
            Assert.Equal(EffectValueType.Float3, acceleration.Type);
            Assert.Equal(new Vector4(0f, -9.8f, 0f, 0f), acceleration.Default);

            Assert.True(library.TryGet("Zen.ColorOverLife", out EffectModuleSource colorOverLife));
            Assert.Equal(EffectStage.Evaluate, colorOverLife.Stage);
            Assert.Equal(EffectValueType.ColorRamp, Assert.Single(colorOverLife.Params).Type);
            Assert.True(colorOverLife.IsReadOnly("Age"));
            Assert.False(colorOverLife.IsReadOnly("Color"));

            Assert.True(library.TryGet("Zen.CollideDepth", out EffectModuleSource collide));
            Assert.Equal("CollisionCount", Assert.Single(collide.DeclaredAttributes).Name);
        }

        [Fact]
        public void Parser_ReportsMissingHeaderAndBadStage()
        {
            var library = new EffectModuleLibrary();
            Assert.Null(library.AddSource("struct A : IUpdateModule { void update(inout A_View p, UpdateContext ctx) {} };", "E:/virtual/A.slang"));
            Assert.Contains(library.Diagnostics, d => d.Message.Contains("EffectModule"));

            Assert.Null(library.AddSource(
                "[EffectModule(\"T.B\")]\nstruct B : IUpdateModule, IInitModule { };", "E:/virtual/B.slang"));
            Assert.Contains(library.Diagnostics, d => d.Message.Contains("どれか 1 つだけ"));
        }

        [Fact]
        public void Parser_KeepsLineNumbersWhenHoistingImports()
        {
            var library = new EffectModuleLibrary();
            EffectModuleSource? module = library.AddSource(
                "import ZnShaders.Core.Sampling;\n[EffectModule(\"T.C\")]\n[Writes(\"Position\")]\nstruct C : IInitModule\n{\n    void init(inout C_View p, InitContext ctx) { }\n};\n",
                "E:/virtual/C.slang");
            Assert.NotNull(module);
            Assert.Equal(new[] { "ZnShaders.Core.Sampling" }, module!.Imports);
            Assert.Equal(string.Empty, module.Body.Split('\n')[0]);
            Assert.StartsWith("[EffectModule", module.Body.Split('\n')[1]);
        }

        // ---- 分類とレイアウト ----

        [Fact]
        public void Sparks_ClassifiesBirthStateDisplayConstant()
        {
            EffectPartPlan plan = Plan(EffectPresets.Sparks());
            Assert.Equal(EffectAttributeClass.State, ClassOf(plan, "Position"));       // Integrate(Update)が書く
            Assert.Equal(EffectAttributeClass.State, ClassOf(plan, "Velocity"));       // Gravity / Drag
            Assert.Equal(EffectAttributeClass.State, ClassOf(plan, "Age"));            // 骨格
            Assert.Equal(EffectAttributeClass.Birth, ClassOf(plan, "InitialVelocity")); // Init だけ
            Assert.Equal(EffectAttributeClass.Birth, ClassOf(plan, "Color"));          // Init + Evaluate(表示用コピー)
            Assert.Equal(EffectAttributeClass.Birth, ClassOf(plan, "Lifetime"));
            Assert.Equal(EffectAttributeClass.Constant, ClassOf(plan, "SpriteRotation"));

            // 保存 = Birth + State。表示 = 描画が読む属性(速度方向の向きなので Velocity も)。
            Assert.All(plan.Attributes, a => Assert.Equal(a.Class is EffectAttributeClass.Birth or EffectAttributeClass.State, a.IsStored));
            Assert.True(plan.FindAttribute("Velocity")!.IsDisplayed);
            Assert.True(plan.FindAttribute("SpriteRotation")!.IsDisplayed);
            Assert.All(plan.Attributes.Where(a => a.IsStored), a => Assert.Equal(0, a.StoredOffset % 16));
            Assert.Equal(512, plan.Capacity);
        }

        [Fact]
        public void EvaluateOnlyAttribute_IsDisplayAndNotStored()
        {
            EffectAsset asset = EffectPresets.Sparks();
            asset.Parts[0].Behavior.Add(EffectPresets.Module("Zen.RotationRate"));
            EffectPartPlan plan = Plan(asset);
            EffectAttributePlan rotation = plan.FindAttribute("SpriteRotation")!;
            Assert.Equal(EffectAttributeClass.Display, rotation.Class);
            Assert.False(rotation.IsStored);
            Assert.True(rotation.IsDisplayed);
        }

        [Fact]
        public void InputCapture_BirthInEvaluate_AddsStoredHiddenAttribute()
        {
            EffectAsset current = EffectPresets.MovingSmoke();
            EffectPartPlan currentPlan = Plan(current);
            Assert.DoesNotContain(currentPlan.Attributes, a => a.IsCapturedInput);

            EffectAsset birth = EffectPresets.MovingSmoke();
            EffectModuleInstance scale = birth.Parts[0].Behavior.Single(m => m.Module == "Zen.ScaleAlpha");
            scale.Params[0].Capture = EffectInputCapture.Birth;
            EffectPartPlan birthPlan = Plan(birth);
            EffectAttributePlan captured = Assert.Single(birthPlan.Attributes, a => a.IsCapturedInput);
            Assert.Equal("zfxIn_Strength", captured.Name);
            Assert.Equal(EffectAttributeClass.Birth, captured.Class);
            Assert.True(captured.IsStored);

            string text = EffectCodeGenerator.Generate(birthPlan, "Smoke").Text;
            Assert.Contains("p.zfxIn_Strength = EffectInputFloat(0u)", text);
            Assert.Contains("m.alpha = p.zfxIn_Strength;", text);
        }

        [Fact]
        public void Analyzer_RejectsUnknownAttributeFrameworkWriteAndMissingModule()
        {
            var library = Library();
            library.AddSource("[EffectModule(\"T.Unknown\")]\n[Writes(\"Heat\")]\nstruct U : IUpdateModule { void update(inout U_View p, UpdateContext ctx) { } };", "E:/virtual/U.slang");
            library.AddSource("[EffectModule(\"T.WriteAge\")]\n[Writes(\"Age\")]\nstruct W : IUpdateModule { void update(inout W_View p, UpdateContext ctx) { } };", "E:/virtual/W.slang");
            EffectAsset asset = EffectPresets.Sparks();
            asset.Parts[0].Behavior.Add(EffectPresets.Module("T.Unknown"));
            asset.Parts[0].Behavior.Add(EffectPresets.Module("T.WriteAge"));
            asset.Parts[0].Behavior.Add(EffectPresets.Module("T.DoesNotExist"));

            var diagnostics = new List<EffectDiagnostic>();
            Assert.Null(EffectPartAnalyzer.Analyze(asset, asset.Parts[0], library, diagnostics));
            Assert.Contains(diagnostics, d => d.Message.Contains("未定義の属性 'Heat'") && d.Hint != null);
            Assert.Contains(diagnostics, d => d.Message.Contains("'Age' は骨格が管理する属性"));
            Assert.Contains(diagnostics, d => d.Message.Contains("'T.DoesNotExist' が見つかりません"));
        }

        [Fact]
        public void Analyzer_WarnsWhenUpdateReadsEvaluateOnlyAttribute()
        {
            var library = Library();
            library.AddSource("[EffectModule(\"T.ReadRot\")]\n[Reads(\"SpriteRotation\")]\n[Writes(\"Velocity\")]\nstruct R : IUpdateModule { void update(inout R_View p, UpdateContext ctx) { } };", "E:/virtual/R.slang");
            EffectAsset asset = EffectPresets.Sparks();
            asset.Parts[0].Behavior.Add(EffectPresets.Module("Zen.RotationRate"));
            asset.Parts[0].Behavior.Add(EffectPresets.Module("T.ReadRot"));
            var diagnostics = new List<EffectDiagnostic>();
            Assert.NotNull(EffectPartAnalyzer.Analyze(asset, asset.Parts[0], library, diagnostics));
            Assert.Contains(diagnostics, d => d.Severity == EffectDiagnosticSeverity.Warning && d.Message.Contains("次フレームの Update に戻らない"));
        }

        // ---- コード生成の性質 ----

        [Fact]
        public void ParamValueChange_KeepsSourceAndChangesOnlyBlob()
        {
            EffectAsset a = EffectPresets.Sparks();
            EffectAsset b = EffectPresets.Sparks();
            b.Parts[0].Id = a.Parts[0].Id;
            for (int i = 0; i < a.Parts[0].Behavior.Count; i++)
            {
                b.Parts[0].Behavior[i].Id = a.Parts[0].Behavior[i].Id;
            }
            b.Parts[0].Behavior.Single(m => m.Module == "Zen.Drag").Params[0].Value = new Vector4(3f, 0f, 0f, 0f);
            b.Parts[0].Spawn[0].Count = 200;

            EffectPartPlan planA = Plan(a);
            EffectPartPlan planB = Plan(b);
            Assert.Equal(EffectCodeGenerator.Generate(planA, "S").Text, EffectCodeGenerator.Generate(planB, "S").Text);
            Assert.NotEqual(planA.ParamBlob, planB.ParamBlob);
        }

        [Fact]
        public void RandomSalt_FollowsInstanceNotPosition()
        {
            EffectAsset asset = EffectPresets.Sparks();
            EffectModuleInstance lifetime = asset.Parts[0].Behavior[0];
            uint before = Plan(asset).Modules.Single(m => m.Instance == lifetime).Salt;
            asset.Parts[0].Behavior.RemoveAt(0);
            asset.Parts[0].Behavior.Insert(3, lifetime);
            uint after = Plan(asset).Modules.Single(m => m.Instance == lifetime).Salt;
            Assert.Equal(before, after);
        }

        [Fact]
        public void Ramp_SamplesStopsLinearly()
        {
            var stops = new List<EffectRampStop>
            {
                new() { Time = 0f, Value = new Vector4(0f) },
                new() { Time = 1f, Value = new Vector4(2f) },
            };
            Assert.Equal(1f, EffectPartAnalyzer.SampleRamp(stops, 0.5f, default).X, 5);
            Assert.Equal(0f, EffectPartAnalyzer.SampleRamp(stops, -1f, default).X, 5);
            Assert.Equal(2f, EffectPartAnalyzer.SampleRamp(stops, 2f, default).X, 5);
        }

        // ---- アセットの往復 ----

        [Fact]
        public void EffectAsset_RoundTripsThroughZtfs()
        {
            var types = new AssetTypeRegistry();
            EffectContribution.Register(types);
            var serializer = new AssetSerializer(types);
            EffectAsset asset = EffectPresets.MovingSmoke();
            string path = Path.Combine(Path.GetTempPath(), $"effect_{Guid.NewGuid():N}.znasset");
            try
            {
                File.WriteAllBytes(path, serializer.Write(asset, AssetId.New(), editorMetadata: null));
                EffectAsset back = Assert.IsType<EffectAsset>(serializer.Read(path));
                Assert.Equal(asset.Parts[0].Behavior.Select(m => m.Module), back.Parts[0].Behavior.Select(m => m.Module));
                Assert.Equal(asset.Parts[0].Behavior.Select(m => m.Id), back.Parts[0].Behavior.Select(m => m.Id));
                Assert.Equal("Strength", Assert.Single(back.Inputs).Name);
                EffectParamValue ramp = back.Parts[0].Behavior.Single(m => m.Module == "Zen.ColorOverLife").Params[0];
                Assert.Equal(3, ramp.Stops.Count);
                Assert.Equal(EffectSpawnerKind.PerDistance, back.Parts[0].Spawn[0].Kind);
                Assert.Equal(asset.BoundsMax, back.BoundsMax);
            }
            finally
            {
                File.Delete(path);
            }
        }

        // ---- 実コンパイル(Zen-ShaderCompiler があるときだけ)----

        private static EffectCompiler? CompilerOrNull(EffectModuleLibrary library)
        {
            var compiler = new EffectCompiler(library);
            return compiler.ShaderCompiler.IsAvailable ? compiler : null;
        }

        [Fact]
        public void Presets_CompileToKernels()
        {
            EffectCompiler? compiler = CompilerOrNull(Library());
            if (compiler == null)
            {
                return;
            }
            foreach ((string name, EffectAsset asset) in new[]
                     {
                         ("Sparks", EffectPresets.Sparks()),
                         ("MovingSmoke", EffectPresets.MovingSmoke()),
                         ("Debris", EffectPresets.Debris()),
                     })
            {
                EffectCompileResult result = compiler.Compile(asset, name);
                Assert.False(result.HasErrors, name + ":\n" + string.Join("\n", result.Diagnostics) + "\n" + result.Parts.FirstOrDefault()?.Source.Text);
                EffectPartCompileResult part = Assert.Single(result.Parts);
                Assert.Equal(EffectCodeGenerator.GeneratedEntries.OrderBy(e => e), part.Kernels.Keys.OrderBy(e => e));
                Assert.Equal(EffectCodeGenerator.FixedEntries.OrderBy(e => e), result.FixedKernels.Keys.OrderBy(e => e));
                Assert.All(part.Kernels.Values, dxil => Assert.True(dxil.Length > 0));
            }
        }

        [Fact]
        public void WritingReadOnlyAttribute_ErrorPointsAtModuleLineWithHint()
        {
            EffectModuleLibrary library = Library();
            const string path = "E:/virtual/Effects/BadWrite.slang";
            library.AddSource(
                "[EffectModule(\"T.BadWrite\")]\n" +
                "[Reads(\"Age\")]\n" +
                "[Writes(\"Velocity\")]\n" +
                "struct BadWrite : IUpdateModule\n" +
                "{\n" +
                "    void update(inout BadWrite_View p, UpdateContext ctx)\n" +
                "    {\n" +
                "        p.Age = 1.0;\n" +
                "    }\n" +
                "};\n", path);
            EffectCompiler? compiler = CompilerOrNull(library);
            if (compiler == null)
            {
                return;
            }
            EffectAsset asset = EffectPresets.Sparks();
            EffectModuleInstance bad = EffectPresets.Module("T.BadWrite");
            asset.Parts[0].Behavior.Add(bad);

            EffectCompileResult result = compiler.Compile(asset, "BadWrite");
            EffectDiagnostic error = Assert.Single(result.Diagnostics, d => d.Severity == EffectDiagnosticSeverity.Error);
            Assert.Equal(path, error.File);
            Assert.Equal(8, error.Line);
            Assert.Equal(bad.Id, error.ModuleInstance);
            Assert.Contains("[Writes(\"Age\")]", error.Hint);
        }

        [Fact]
        public void UndeclaredAttribute_ErrorPointsAtModuleLineWithHint()
        {
            EffectModuleLibrary library = Library();
            const string path = "E:/virtual/Effects/Undeclared.slang";
            library.AddSource(
                "[EffectModule(\"T.Undeclared\")]\n" +
                "[Writes(\"Velocity\")]\n" +
                "struct Undeclared : IUpdateModule\n" +
                "{\n" +
                "    void update(inout Undeclared_View p, UpdateContext ctx)\n" +
                "    {\n" +
                "        p.Velocity += p.Position;\n" +
                "    }\n" +
                "};\n", path);
            EffectCompiler? compiler = CompilerOrNull(library);
            if (compiler == null)
            {
                return;
            }
            EffectAsset asset = EffectPresets.Sparks();
            asset.Parts[0].Behavior.Add(EffectPresets.Module("T.Undeclared"));

            EffectCompileResult result = compiler.Compile(asset, "Undeclared");
            EffectDiagnostic error = Assert.Single(result.Diagnostics, d => d.Severity == EffectDiagnosticSeverity.Error);
            Assert.Equal(path, error.File);
            Assert.Equal(7, error.Line);
            Assert.Contains("[Reads(\"Position\")]", error.Hint);
        }

        [Fact]
        public void GlobalShaderParameter_IsRejected()
        {
            EffectModuleLibrary library = Library();
            const string path = "E:/virtual/Effects/Sneaky.slang";
            library.AddSource(
                "[EffectModule(\"T.Sneaky\")]\n" +
                "[Writes(\"Velocity\")]\n" +
                "struct Sneaky : IUpdateModule\n" +
                "{\n" +
                "    void update(inout Sneaky_View p, UpdateContext ctx) { p.Velocity *= 1.0; }\n" +
                "};\n" +
                "RWByteAddressBuffer gSneakyOutput;\n", path);
            EffectCompiler? compiler = CompilerOrNull(library);
            if (compiler == null)
            {
                return;
            }
            EffectAsset asset = EffectPresets.Sparks();
            asset.Parts[0].Behavior.Add(EffectPresets.Module("T.Sneaky"));

            EffectCompileResult result = compiler.Compile(asset, "Sneaky");
            EffectDiagnostic error = Assert.Single(result.Diagnostics, d => d.Code == "ZFX0001");
            Assert.Contains("gSneakyOutput", error.Message);
            Assert.Equal(path, error.File);
            Assert.Equal(7, error.Line);
        }
    }
}
