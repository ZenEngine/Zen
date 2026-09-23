using System;
using System.Diagnostics;
using System.IO;
using System.Linq;
using Xunit;
using ZenEditor.Effect;
using ZenEditor.Effect.Compile;
using ZenEditor.Effect.Modules;
using ZenEditor.Mathematics;

namespace ZenEditor.Tests
{
    /// <summary>
    /// モジュールの参照制限(EffectSystem.md §2-4)と、それを支える周辺(整数の値域・シェーダキャッシュの版・コンパイラの期限)。
    /// 2026-09-23 のレビュー指摘(Evaluate から保存バッファへ書けた / import 先の変更がキャッシュに効かない / 期限が効かない /
    /// 整数が float で丸まる)の回帰テスト。
    /// </summary>
    public class EffectContractTests
    {
        private static EffectModuleLibrary Library() => EffectModuleLibrary.Load();

        private static EffectCompiler? CompilerOrNull(EffectModuleLibrary library)
        {
            var compiler = new EffectCompiler(library);
            return compiler.ShaderCompiler.IsAvailable ? compiler : null;
        }

        private static string EvaluateModule(string name, string body, string imports = "") =>
            imports +
            $"[EffectModule(\"T.{name}\")]\n" +
            "[Reads(\"Age\")]\n" +
            "[Writes(\"Color\")]\n" +
            $"struct {name} : IEvaluateModule\n" +
            "{\n" +
            $"    void evaluate(inout {name}_View p, EvaluateContext ctx)\n" +
            "    {\n" +
            body +
            "    }\n" +
            "};\n";

        /// <summary>
        /// 骨格の関数を直接呼ぶ(型名を書かないので字句検査には掛からない)→ 本番のカーネルは通ってしまうが、
        /// 取り決めしか見えない検査用の翻訳単位で落ちる = ZFX0003。カーネルは cook に載せない。
        /// </summary>
        [Fact]
        public void EvaluateCallingSkeletonInternals_IsRejected_ZFX0003()
        {
            EffectModuleLibrary library = Library();
            const string path = "E:/virtual/Effects/Sneaky.slang";
            Assert.NotNull(library.AddSource(EvaluateModule("SneakyStore", "        EffectParticles().Store(0u, 123u);\n"), path));
            EffectCompiler? compiler = CompilerOrNull(library);
            if (compiler == null)
            {
                return;
            }
            EffectAsset asset = EffectPresets.Sparks();
            asset.Parts[0].Behavior.Add(EffectPresets.Module("T.SneakyStore"));
            EffectCompileResult result = compiler.Compile(asset, "Sneaky");
            EffectDiagnostic error = Assert.Single(result.Diagnostics, d => d.Code == "ZFX0003");
            Assert.Equal(path, error.File);
            Assert.Equal(8, error.Line); // 本文の EffectParticles() の行
            Assert.True(result.HasErrors);
            Assert.Empty(result.Parts[0].Kernels); // 参照制限を満たさないカーネルは出さない
        }

        [Fact]
        public void ImportOfSkeleton_IsRejected_ZFX0003()
        {
            var library = new EffectModuleLibrary();
            Assert.Null(library.AddSource(
                EvaluateModule("ImportsSkeleton", "        p.Color = float4(1.0);\n", "import ZnShaders.Effects.EffectSimulation;\n"),
                "E:/virtual/ImportsSkeleton.slang"));
            EffectDiagnostic error = Assert.Single(library.Diagnostics, d => d.Code == "ZFX0003");
            Assert.Equal(1, error.Line);
        }

        [Theory]
        [InlineData("        zfxChannelWriter w; w.buffer = 3u;\n", "zfxChannelWriter")]   // 書き口を自分で作る
        [InlineData("        EffectChannel c; c.zfxIndex = 7u;\n", "zfxIndex")]               // ランタイムが詰める欄
        [InlineData("        __intrinsic_asm \"x\";\n", "__intrinsic_asm")]                  // コンパイラ組み込み
        public void ReservedNames_AreRejected_ZFX0002(string body, string word)
        {
            var library = new EffectModuleLibrary();
            Assert.Null(library.AddSource(EvaluateModule("Reserved", body), "E:/virtual/Reserved.slang"));
            Assert.Contains(library.Diagnostics, d => d.Code == "ZFX0002" && d.Message.Contains(word));
        }

        [Fact]
        public void PreprocessorDirective_IsRejected_ZFX0002()
        {
            var library = new EffectModuleLibrary();
            Assert.Null(library.AddSource(
                "#define WRITE(x) x\n" + EvaluateModule("Macro", "        p.Color = float4(1.0);\n"), "E:/virtual/Macro.slang"));
            EffectDiagnostic error = Assert.Single(library.Diagnostics, d => d.Code == "ZFX0002");
            Assert.Equal(1, error.Line);
        }

        /// <summary>標準モジュールは全部、取り決めしか見えない翻訳単位でもコンパイルできる(検査が誤検出しない)。</summary>
        [Fact]
        public void Presets_PassTheReferenceProbe()
        {
            EffectCompiler? compiler = CompilerOrNull(Library());
            if (compiler == null)
            {
                return;
            }
            foreach (EffectAsset asset in new[] { EffectPresets.Sparks(), EffectPresets.MovingSmoke(), EffectPresets.Debris() })
            {
                EffectCompileResult result = compiler.Compile(asset, "Probe");
                Assert.DoesNotContain(result.Diagnostics, d => d.Code == "ZFX0003");
                Assert.False(result.HasErrors, string.Join("\n", result.Diagnostics));
                Assert.All(result.Parts, p => Assert.Equal(3, p.Kernels.Count));
            }
        }

        // ---- 整数の値域(資産は float で持つ)----

        [Fact]
        public void IntegerBeyondExactFloatRange_IsAnError_ZFX0004()
        {
            Assert.Null(EffectTypes.CheckExactInteger(EffectValueType.Int, new Vector4(16777216f, 0f, 0f, 0f)));
            Assert.Null(EffectTypes.CheckExactInteger(EffectValueType.Int, new Vector4(-16777216f, 0f, 0f, 0f)));
            Assert.NotNull(EffectTypes.CheckExactInteger(EffectValueType.Int, new Vector4(16777218f, 0f, 0f, 0f)));
            Assert.NotNull(EffectTypes.CheckExactInteger(EffectValueType.Int, new Vector4(1.5f, 0f, 0f, 0f)));
            Assert.NotNull(EffectTypes.CheckExactInteger(EffectValueType.Uint, new Vector4(-1f, 0f, 0f, 0f)));
            Assert.Null(EffectTypes.CheckExactInteger(EffectValueType.Float, new Vector4(1e30f, 0f, 0f, 0f)));

            EffectAsset asset = EffectPresets.Sparks();
            asset.Inputs.Add(new EffectInput { Name = "Big", Type = EffectValueType.Int, Default = new Vector4(3e7f, 0f, 0f, 0f) });
            EffectCompileResult result = new EffectCompiler(Library()).Compile(asset, "Big", new EffectCompileOptions { CompileShaders = false });
            EffectDiagnostic error = Assert.Single(result.Diagnostics, d => d.Code == "ZFX0004");
            Assert.Contains("Big", error.Message);
        }

        // ---- シェーダキャッシュの版 ----

        /// <summary>import 先(検索パス配下のどのファイルでも)の内容が変われば版が変わる。更新時刻を戻しても内容で分かる。</summary>
        [Fact]
        public void SourceStamp_FollowsContentOfAnyFileUnderTheSearchPath()
        {
            string root = Path.Combine(Path.GetTempPath(), "ZenEffectStampTest", Guid.NewGuid().ToString("N"));
            string nested = Path.Combine(root, "ZnShaders", "Core");
            Directory.CreateDirectory(nested);
            try
            {
                string helper = Path.Combine(nested, "Helper.slang");
                File.WriteAllText(helper, "public int Answer() { return 1; }");
                DateTime written = File.GetLastWriteTimeUtc(helper);
                string before = EffectSourceStamp.HashDirectory(root);
                Assert.Equal(before, EffectSourceStamp.HashDirectory(root));

                File.WriteAllText(helper, "public int Answer() { return 2; }"); // 長さも同じ
                File.SetLastWriteTimeUtc(helper, written.AddSeconds(1));
                Assert.NotEqual(before, EffectSourceStamp.HashDirectory(root));

                File.WriteAllText(Path.Combine(nested, "Added.slang"), "// new");
                string withAdded = EffectSourceStamp.HashDirectory(root);
                File.Delete(Path.Combine(nested, "Added.slang"));
                Assert.NotEqual(withAdded, EffectSourceStamp.HashDirectory(root));
            }
            finally
            {
                Directory.Delete(root, recursive: true);
            }
        }

        // ---- コンパイラの期限と取り消し ----

        /// <summary>終わらないコンパイラ(出力も閉じない)でも、期限で止まって戻る。</summary>
        [Fact]
        public void HangingCompiler_IsStoppedAtTheTimeout()
        {
            if (!OperatingSystem.IsWindows())
            {
                return;
            }
            string dir = Path.Combine(Path.GetTempPath(), "ZenEffectHangTest", Guid.NewGuid().ToString("N"));
            Directory.CreateDirectory(dir);
            try
            {
                string fake = Path.Combine(dir, "hang.cmd");
                File.WriteAllText(fake, "@ping -n 60 127.0.0.1\r\n"); // 出力を開いたまま 60 秒
                var compiler = new EffectShaderCompiler(fake, dir) { Timeout = TimeSpan.FromSeconds(1) };
                var watch = Stopwatch.StartNew();
                EffectShaderOutput output = compiler.Compile("// probe", "Hang.slang", "Main");
                watch.Stop();
                Assert.False(output.Succeeded);
                Assert.Contains("止めました", output.Log);
                Assert.True(watch.Elapsed < TimeSpan.FromSeconds(20), $"took {watch.Elapsed}");
            }
            finally
            {
                try { Directory.Delete(dir, recursive: true); } catch (IOException) { }
            }
        }

        [Fact]
        public void CancelledCompile_Throws()
        {
            if (!OperatingSystem.IsWindows())
            {
                return;
            }
            string dir = Path.Combine(Path.GetTempPath(), "ZenEffectHangTest", Guid.NewGuid().ToString("N"));
            Directory.CreateDirectory(dir);
            try
            {
                string fake = Path.Combine(dir, "hang.cmd");
                File.WriteAllText(fake, "@ping -n 60 127.0.0.1\r\n");
                var compiler = new EffectShaderCompiler(fake, dir);
                using var cancel = new System.Threading.CancellationTokenSource(TimeSpan.FromMilliseconds(500));
                var watch = Stopwatch.StartNew();
                Assert.ThrowsAny<OperationCanceledException>(() => compiler.Compile("// probe", "Cancel.slang", "Main", cancel.Token));
                Assert.True(watch.Elapsed < TimeSpan.FromSeconds(20), $"took {watch.Elapsed}");
            }
            finally
            {
                try { Directory.Delete(dir, recursive: true); } catch (IOException) { }
            }
        }
    }
}
