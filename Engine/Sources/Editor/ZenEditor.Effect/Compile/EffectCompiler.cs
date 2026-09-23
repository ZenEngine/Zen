using System;
using System.Collections.Generic;
using System.Linq;
using System.Text.RegularExpressions;
using System.Threading.Tasks;
using ZenEditor.Effect.Modules;

namespace ZenEditor.Effect.Compile
{
    public sealed class EffectCompileOptions
    {
        /// <summary>false なら解析とコード生成まで(シェーダコンパイラを呼ばない)。</summary>
        public bool CompileShaders { get; init; } = true;

        /// <summary>取り消し(エディタのライブプレビューが古い cook を打ち切る)。コンパイラのプロセスも止める。</summary>
        public System.Threading.CancellationToken CancellationToken { get; init; }
    }

    /// <summary>Part 1 つの結果。</summary>
    public sealed class EffectPartCompileResult
    {
        public required EffectPartPlan Plan { get; init; }
        public required EffectGeneratedSource Source { get; init; }

        /// <summary>エントリ名 → DXIL(Update / Init / Evaluate)。コンパイルしていない・失敗した分は無い。</summary>
        public Dictionary<string, byte[]> Kernels { get; } = new(StringComparer.Ordinal);
    }

    public sealed class EffectCompileResult
    {
        public List<EffectPartCompileResult> Parts { get; } = new();

        public List<EffectDiagnostic> Diagnostics { get; } = new();

        public bool HasErrors => Diagnostics.Any(d => d.Severity == EffectDiagnosticSeverity.Error);
    }

    /// <summary>
    /// Effect をコンパイルする: Part ごとに解析 → コード生成 → エントリごとにコンパイル → 機械検査
    /// (モジュールがグローバル引数を宣言していないこと。EffectSystem.md §2-4)→ 診断をモジュールファイルとスタックへ戻す。
    /// </summary>
    public sealed class EffectCompiler
    {
        // "error[E30011]: msg" / "warning[E…]: msg"
        private static readonly Regex MessageLine = new(@"^\s*(error|warning|fatal error)(?:\[([^\]]*)\])?:\s*(.*)$", RegexOptions.Compiled);

        // " --> path:LINE:COL"
        private static readonly Regex LocationLine = new(@"^\s*-->\s*(.*?):(\d+):(\d+)\s*$", RegexOptions.Compiled);

        private static readonly Regex AttributeAccess = new(@"\bp\.(\w+)", RegexOptions.Compiled);

        private readonly EffectModuleLibrary _library;
        private readonly EffectShaderCompiler _shaderCompiler;

        public EffectCompiler(EffectModuleLibrary library, EffectShaderCompiler? shaderCompiler = null)
        {
            _library = library;
            _shaderCompiler = shaderCompiler ?? new EffectShaderCompiler();
        }

        public EffectShaderCompiler ShaderCompiler => _shaderCompiler;

        public EffectCompileResult Compile(EffectAsset asset, string effectName, EffectCompileOptions? options = null)
        {
            options ??= new EffectCompileOptions();
            asset.EnsureShape();
            var result = new EffectCompileResult();

            // 読めなかったモジュールファイルは、この Effect が使うかどうか分からないので警告に落とす
            // (使っていれば「見つかりません」のエラーが別に出る)。
            foreach (EffectDiagnostic d in _library.Diagnostics)
            {
                result.Diagnostics.Add(d.Severity == EffectDiagnosticSeverity.Error ? d with { Severity = EffectDiagnosticSeverity.Warning } : d);
            }

            foreach (EffectInput input in asset.Inputs)
            {
                if (EffectTypes.CheckExactInteger(input.Type, input.Default) is { } problem)
                {
                    result.Diagnostics.Add(new EffectDiagnostic(EffectDiagnosticSeverity.Error,
                        $"Input '{input.Name}' の既定値: {problem}", Code: "ZFX0004", Hint: EffectTypes.ExactIntegerHint));
                }
            }

            var partIds = new HashSet<Guid>();
            foreach (EffectPart part in asset.Parts)
            {
                if (!partIds.Add(part.Id))
                {
                    result.Diagnostics.Add(EffectDiagnostic.Error($"Part '{part.Name}' の Id が重複しています。", part: part.Id));
                }
                if (!part.Enabled)
                {
                    continue;
                }
                EffectPartPlan? plan = EffectPartAnalyzer.Analyze(asset, part, _library, result.Diagnostics);
                if (plan == null)
                {
                    continue;
                }
                EffectGeneratedSource source = EffectCodeGenerator.Generate(plan, effectName);
                result.Parts.Add(new EffectPartCompileResult { Plan = plan, Source = source });
            }

            if (!options.CompileShaders)
            {
                return result;
            }
            if (!_shaderCompiler.IsAvailable)
            {
                result.Diagnostics.Add(EffectDiagnostic.Warning(
                    "Zen-ShaderCompiler.exe または Engine/Shaders/Private が見つからないので、シェーダのコンパイルと検査を省きました。"));
                return result;
            }

            // エントリ単位で並列にコンパイルする(プロセス起動が支配的なので効く)。Part ごとに参照制限の検査用
            // (取り決めしか見えない翻訳単位。EffectCodeGenerator.GenerateProbe)も同じ並びでコンパイルする。
            var jobs = new List<(EffectPartCompileResult Part, string Entry, EffectGeneratedSource Source)>();
            foreach (EffectPartCompileResult part in result.Parts)
            {
                foreach (string entry in EffectCodeGenerator.GeneratedEntries)
                {
                    jobs.Add((part, entry, part.Source));
                }
                jobs.Add((part, EffectCodeGenerator.EntryProbe, EffectCodeGenerator.GenerateProbe(part.Plan, effectName)));
            }
            var outputs = new EffectShaderOutput[jobs.Count];
            Parallel.For(0, jobs.Count, new ParallelOptions { CancellationToken = options.CancellationToken }, i =>
            {
                (_, string entry, EffectGeneratedSource source) = jobs[i];
                outputs[i] = _shaderCompiler.Compile(source.Text, source.VirtualPath, entry, options.CancellationToken);
            });

            var seen = new HashSet<string>(StringComparer.Ordinal);
            for (int i = 0; i < jobs.Count; i++)
            {
                (EffectPartCompileResult part, string entry, EffectGeneratedSource source) = jobs[i];
                EffectShaderOutput output = outputs[i];
                if (entry == EffectCodeGenerator.EntryProbe)
                {
                    // 本番が通って検査用だけが落ちた = モジュールが骨格など取り決めの外の名前を使っている(ZFX0003)。
                    // 本番も落ちているなら、そちらの診断が本体(検査用の分は重複なので出さない)。
                    bool realSucceeded = EffectCodeGenerator.GeneratedEntries.All(e => part.Kernels.ContainsKey(e));
                    if (!output.Succeeded && realSucceeded)
                    {
                        part.Kernels.Clear(); // 参照制限を満たさないカーネルは cook に載せない
                        var probe = new EffectPartCompileResult { Plan = part.Plan, Source = source };
                        foreach (EffectDiagnostic d in ParseLog(output.Log, probe, succeeded: false))
                        {
                            AddUnique(result.Diagnostics, seen, d with
                            {
                                Severity = EffectDiagnosticSeverity.Error,
                                Code = "ZFX0003",
                                Message = $"取り決め(EffectModule.slang)の外の名前を使っています: {d.Message}",
                                Hint = "モジュールが使えるのは p / ctx / [Param]、EffectModule.slang の公開 API、import した ZnShaders.Core.* だけです"
                                    + "(骨格 EffectSimulation の関数・粒のバッファ・gEffect は使えない)。",
                            });
                        }
                    }
                    continue;
                }
                if (output.Dxil != null)
                {
                    part.Kernels[entry] = output.Dxil;
                    CheckGlobals(part, output.GlobalParameters, result.Diagnostics, seen);
                }
                foreach (EffectDiagnostic d in ParseLog(output.Log, part, succeeded: output.Succeeded))
                {
                    AddUnique(result.Diagnostics, seen, d);
                }
            }
            return result;
        }

        private static void AddUnique(List<EffectDiagnostic> into, HashSet<string> seen, EffectDiagnostic d)
        {
            if (seen.Add($"{d.Severity}|{d.File}|{d.Line}|{d.Column}|{d.Message}|{d.Part}"))
            {
                into.Add(d);
            }
        }

        /// <summary>骨格以外のグローバル引数 = モジュールの違反(EffectSystem.md §2-4 の機械保証)。</summary>
        private static void CheckGlobals(
            EffectPartCompileResult part, IReadOnlyList<string> globals, List<EffectDiagnostic> diagnostics, HashSet<string> seen)
        {
            foreach (string name in globals)
            {
                if (EffectCodeGenerator.FrameworkGlobals.Contains(name, StringComparer.Ordinal))
                {
                    continue;
                }
                EffectModulePlan? culprit = null;
                int line = 0;
                // モジュールは namespace で包んでいるので、リフレクション名は修飾付きのことがある。
                string simple = name.Split(new[] { ':', '.' }, StringSplitOptions.RemoveEmptyEntries).LastOrDefault() ?? name;
                var pattern = new Regex(@"\b" + Regex.Escape(simple) + @"\b");
                foreach (EffectModulePlan m in part.Plan.Modules)
                {
                    string code = EffectModuleParser.StripComments(m.Source.Body);
                    Match match = pattern.Match(code);
                    if (match.Success)
                    {
                        culprit = m;
                        line = code.Take(match.Index).Count(c => c == '\n') + 1;
                        break;
                    }
                }
                AddUnique(diagnostics, seen, new EffectDiagnostic(
                    EffectDiagnosticSeverity.Error,
                    $"モジュールがグローバルなシェーダ引数 '{name}' を宣言しています。参照できるのは p / ctx / [Param] だけです。",
                    Code: "ZFX0001",
                    File: culprit?.Source.FilePath,
                    Line: line,
                    Part: part.Plan.Part.Id,
                    ModuleInstance: culprit?.Instance.Id,
                    Hint: "外から値を渡すなら [Param] にしてください(スタックで定数・乱数範囲・Input を選べます)。"));
            }
        }

        /// <summary>コンパイラの出力を診断へ。位置がモジュールファイルならそのファイル・行とスタック上のインスタンスへ戻す。</summary>
        private static IEnumerable<EffectDiagnostic> ParseLog(string log, EffectPartCompileResult part, bool succeeded)
        {
            if (string.IsNullOrWhiteSpace(log))
            {
                yield break;
            }
            string[] lines = log.Replace("\r\n", "\n").Split('\n');
            bool any = false;
            for (int i = 0; i < lines.Length; i++)
            {
                Match m = MessageLine.Match(lines[i]);
                if (!m.Success)
                {
                    continue;
                }
                string severityText = m.Groups[1].Value;
                string code = m.Groups[2].Value;
                string message = m.Groups[3].Value.Trim();
                if (code is "E39999" or "E40003" || message.StartsWith("import failed", StringComparison.Ordinal))
                {
                    continue; // 後続の連鎖メッセージ(本体のエラーが別にある)
                }
                EffectDiagnosticSeverity severity = severityText == "warning" ? EffectDiagnosticSeverity.Warning : EffectDiagnosticSeverity.Error;

                string? file = null;
                int line = 0, column = 0;
                for (int j = i + 1; j < Math.Min(lines.Length, i + 4); j++)
                {
                    Match loc = LocationLine.Match(lines[j]);
                    if (loc.Success)
                    {
                        file = loc.Groups[1].Value.Trim();
                        line = int.Parse(loc.Groups[2].Value);
                        column = int.Parse(loc.Groups[3].Value);
                        break;
                    }
                }

                any = true;
                EffectModuleSource? module = null;
                if (file != null)
                {
                    part.Source.ModulesByFile.TryGetValue(EffectCodeGenerator.NormalizePath(file), out module);
                }
                if (module != null)
                {
                    EffectModulePlan instance = part.Plan.Modules.First(p => p.Source == module);
                    yield return new EffectDiagnostic(severity, message, code.Length > 0 ? code : null, module.FilePath, line, column,
                        part.Plan.Part.Id, instance.Instance.Id, HintFor(message, module, line));
                }
                else if (file != null && file.EndsWith(part.Source.VirtualPath, StringComparison.OrdinalIgnoreCase))
                {
                    string snippet = line >= 1 ? GetLine(part.Source.Text, line) : string.Empty;
                    yield return new EffectDiagnostic(severity,
                        $"生成コードでエラー(Part '{part.Plan.Part.Name}' の {part.Source.VirtualPath}:{line}): {message}  | {snippet.Trim()}",
                        code.Length > 0 ? code : null, null, 0, 0, part.Plan.Part.Id,
                        Hint: "モジュール名・属性名が生成コードの名前と衝突していないか確認してください(zfx で始まる名前は予約)。");
                }
                else
                {
                    yield return new EffectDiagnostic(severity, message, code.Length > 0 ? code : null, file, line, column, part.Plan.Part.Id);
                }
            }
            if (!succeeded && !any)
            {
                yield return EffectDiagnostic.Error($"Part '{part.Plan.Part.Name}' のコンパイルに失敗しました: {log.Trim()}", part: part.Plan.Part.Id);
            }
        }

        private static string? HintFor(string message, EffectModuleSource module, int line)
        {
            string text = GetLine(module.Body, line);
            IEnumerable<string> touched = AttributeAccess.Matches(text).Select(m => m.Groups[1].Value);
            if (message.Contains("l-value", StringComparison.Ordinal) || message.Contains("setter", StringComparison.OrdinalIgnoreCase))
            {
                string? readOnly = touched.FirstOrDefault(module.IsReadOnly);
                if (readOnly != null)
                {
                    return $"'{readOnly}' は [Reads] だけで宣言されています。書くなら [Writes(\"{readOnly}\")] に入れてください。";
                }
            }
            if (message.Contains(module.ViewTypeName, StringComparison.Ordinal) || message.Contains("member", StringComparison.OrdinalIgnoreCase))
            {
                string? undeclared = touched.FirstOrDefault(n => !module.Accessed.Contains(n, StringComparer.Ordinal));
                if (undeclared != null)
                {
                    return $"'{undeclared}' は宣言されていません。読むなら [Reads(\"{undeclared}\")]、書くなら [Writes(\"{undeclared}\")] を足してください。";
                }
            }
            return null;
        }

        private static string GetLine(string text, int line)
        {
            string[] lines = text.Replace("\r\n", "\n").Split('\n');
            return line >= 1 && line <= lines.Length ? lines[line - 1] : string.Empty;
        }
    }
}
