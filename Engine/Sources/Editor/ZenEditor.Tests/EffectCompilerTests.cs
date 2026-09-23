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

        [Fact]
        public void Parser_RejectsResourcesAndCrossParticleSyncInBody_ZFX0002()
        {
            var library = new EffectModuleLibrary();
            Assert.Null(library.AddSource(
                "[EffectModule(\"T.D\")]\n[Writes(\"Velocity\")]\nstruct D : IUpdateModule\n{\n" +
                "    void update(inout D_View p, UpdateContext ctx)\n    {\n" +
                "        // RWStructuredBuffer はコメントなので見ない\n" +
                "        RWByteAddressBuffer b = ResourceDescriptorHeap[0];\n" +
                "        uint old; InterlockedAdd(old, 1);\n    }\n};\n",
                "E:/virtual/D.slang"));
            EffectDiagnostic[] lint = library.Diagnostics.Where(d => d.Code == "ZFX0002").ToArray();
            Assert.Equal(new[] { "RWByteAddressBuffer", "ResourceDescriptorHeap", "InterlockedAdd" },
                lint.Select(d => d.Message.Split('\'')[1]).ToArray());
            Assert.Equal(new[] { 8, 8, 9 }, lint.Select(d => d.Line).ToArray());
            Assert.Equal(9, lint[0].Column);
            Assert.All(lint, d => Assert.Equal("E:/virtual/D.slang", d.File));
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

        // ---- Channel(EffectSystem.md §4)----

        [Fact]
        public void Debris_ChildPartFromChannel_CarriesGenerationAndBindsChannelParam()
        {
            EffectAsset asset = EffectPresets.Debris();
            var diagnostics = new List<EffectDiagnostic>();
            EffectModuleLibrary library = Library();
            EffectPartPlan debris = EffectPartAnalyzer.Analyze(asset, asset.Parts[0], library, diagnostics)!;
            EffectPartPlan sparks = EffectPartAnalyzer.Analyze(asset, asset.Parts[1], library, diagnostics)!;
            Assert.DoesNotContain(diagnostics, d => d.Severity == EffectDiagnosticSeverity.Error);
            Assert.Equal(new[] { "Impacts" }, debris.Channels);

            // 自前の spawner だけの Part は世代 0 固定(隠し属性なし)。FromChannel で生まれる Part は世代を保存する。
            Assert.False(debris.HasGeneration);
            Assert.Null(debris.FindAttribute(EffectPartAnalyzer.GenerationAttribute));
            Assert.True(sparks.HasGeneration);
            EffectAttributePlan generation = sparks.FindAttribute(EffectPartAnalyzer.GenerationAttribute)!;
            Assert.Equal(EffectAttributeClass.Birth, generation.Class);
            Assert.True(generation.IsStored);

            string debrisText = EffectCodeGenerator.Generate(debris, "Debris").Text;
            Assert.Contains("m.hitChannel = EffectParamChannel(", debrisText);
            Assert.Contains("EffectMakeUpdateContext(p.UniqueId, 0u)", debrisText);
            string sparksText = EffectCodeGenerator.Generate(sparks, "Debris").Text;
            Assert.Contains("p.zfxGeneration = ctx.zfxChannels.generation;", sparksText);
            Assert.Contains("EffectMakeUpdateContext(p.UniqueId, p.zfxGeneration)", sparksText);
        }

        [Fact]
        public void Channel_UnknownNameIsRejectedForParamAndSpawner()
        {
            EffectAsset asset = EffectPresets.Debris();
            asset.Channels.Clear();
            var diagnostics = new List<EffectDiagnostic>();
            Assert.Null(EffectPartAnalyzer.Analyze(asset, asset.Parts[0], Library(), diagnostics));
            Assert.Null(EffectPartAnalyzer.Analyze(asset, asset.Parts[1], Library(), diagnostics));
            Assert.Contains(diagnostics, d => d.Message.Contains("hitChannel") && d.Message.Contains("'Impacts' がありません"));
            Assert.Contains(diagnostics, d => d.Message.Contains("FromChannel") && d.Message.Contains("'Impacts' がありません"));
        }

        [Fact]
        public void Channel_UnboundParamCompilesAsNone()
        {
            // CollideDepth の hitChannel を結び付けない = emit は何もしない(0xFFFFFFFF)。
            EffectPartPlan plan = Plan(EffectPresets.Debris() is var a ? Only(a, 0, withoutChannelBinding: true) : null!);
            EffectParamPlan hit = plan.Modules.Single(m => m.Source.Id == "Zen.CollideDepth").Params.Single(p => p.Param.Name == "hitChannel");
            Assert.Equal(0xFFFFFFFFu, System.BitConverter.ToUInt32(plan.ParamBlob, hit.Offset));
        }

        private static EffectAsset Only(EffectAsset asset, int part, bool withoutChannelBinding)
        {
            asset.Parts = new List<EffectPart> { asset.Parts[part] };
            if (withoutChannelBinding)
            {
                foreach (EffectModuleInstance m in asset.Parts[0].Behavior)
                {
                    m.Params.RemoveAll(p => p.Name == "hitChannel");
                }
            }
            return asset;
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

        /// <summary>
        /// エディタのライブプレビューの経路: メモリ上の資産を任意のディレクトリへ cook する(DXIL は隣の cas/)。
        /// 出力は %TEMP%/ZenEffectCookTest に残す(ランタイムで preview.effectfile に渡して手で確かめられる)。
        /// </summary>
        [Fact]
        public void CookToFile_WritesSelfContainedProductIntoAnyDirectory()
        {
            if (CompilerOrNull(Library()) == null)
            {
                return;
            }
            string directory = Path.Combine(Path.GetTempPath(), "ZenEffectCookTest");
            string output = Path.Combine(directory, "live1.cooked.znasset");
            if (File.Exists(output))
            {
                File.Delete(output);
            }
            var id = AssetId.New();
            EffectCompileResult? result = ZenEditor.Effect.Cook.EffectCooker.CookToFile(
                EffectPresets.Debris(), id, AssetTypeId.Of(typeof(EffectAsset)), "Debris", output, Library(), out string? failure);
            Assert.True(result != null, failure);
            Assert.False(result!.HasErrors, string.Join("\n", result.Diagnostics));
            Assert.True(AssetFile.TryReadHeader(output, out AssetFileHeader header));
            Assert.Equal(id, header.AssetId);
            Assert.True(header.IsProduct);
            Assert.NotEmpty(Directory.EnumerateFiles(Path.Combine(directory, "cas"), "*", SearchOption.AllDirectories));

            // エラーのある中身は書かない(前の出力を壊さない)。
            EffectAsset broken = EffectPresets.Sparks();
            broken.Parts[0].Behavior.Add(EffectPresets.Module("T.Missing"));
            string brokenOutput = Path.Combine(directory, "broken.cooked.znasset");
            EffectCompileResult? brokenResult = ZenEditor.Effect.Cook.EffectCooker.CookToFile(
                broken, id, AssetTypeId.Of(typeof(EffectAsset)), "Broken", brokenOutput, Library(), out _);
            Assert.True(brokenResult!.HasErrors);
            Assert.False(File.Exists(brokenOutput));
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
                Assert.Equal(asset.Parts.Count, result.Parts.Count);
                foreach (EffectPartCompileResult part in result.Parts)
                {
                    Assert.Equal(EffectCodeGenerator.GeneratedEntries.OrderBy(e => e), part.Kernels.Keys.OrderBy(e => e));
                    Assert.All(part.Kernels.Values, dxil => Assert.True(dxil.Length > 0));
                }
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
                "Texture2D<float4> gSneakyOutput;\n", path); // RW* / ヒープは字句検査(ZFX0002)が先に止める。それ以外のグローバルはここで捕まる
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
