using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Text.RegularExpressions;
using ZenEditor.Effect.Compile;
using ZenEditor.Mathematics;

namespace ZenEditor.Effect.Modules
{
    /// <summary>モジュールの段階(実装しているインターフェースで決まる)。</summary>
    public enum EffectStage : byte
    {
        Init = 0,
        Update = 1,
        Evaluate = 2,
    }

    /// <summary>モジュールの <c>[Param]</c> 1 つ。<see cref="Display"/> は <c>[LinearColor]</c> の印(エディタの部品だけ)。</summary>
    public sealed record EffectModuleParam(string Name, EffectValueType Type, Vector4 Default, int Line,
        EffectValueDisplay Display = EffectValueDisplay.Value);

    /// <summary>モジュールが <c>[ParticleAttribute]</c> で宣言した独自属性。</summary>
    public sealed record EffectDeclaredAttribute(string Name, EffectValueType Type, int Line);

    /// <summary>
    /// モジュールファイル(.slang)1 本を読んだ結果(EffectModule.slang 冒頭の取り決め)。
    /// 見出しはテキストとして読む(コンパイルしなくても id・段階・属性・パラメータが分かる = スタック UI と検査に使う)。
    /// 本文(<see cref="Body"/>)は import 行を空行に置き換えたもの(行番号を保ち、診断をファイルの行へ戻すため)。
    /// </summary>
    public sealed class EffectModuleSource
    {
        public required string FilePath { get; init; }
        public required string Id { get; init; }
        public required string Menu { get; init; }
        public required string StructName { get; init; }
        public required EffectStage Stage { get; init; }
        public required IReadOnlyList<string> Reads { get; init; }
        public required IReadOnlyList<string> Writes { get; init; }
        public required IReadOnlyList<EffectDeclaredAttribute> DeclaredAttributes { get; init; }
        public required IReadOnlyList<EffectModuleParam> Params { get; init; }
        public required IReadOnlyList<string> Imports { get; init; }
        public required string Body { get; init; }

        /// <summary>読む属性(Reads ∪ Writes)。</summary>
        public IEnumerable<string> Accessed => Reads.Union(Writes, StringComparer.Ordinal);

        public bool IsReadOnly(string attribute) =>
            Reads.Contains(attribute, StringComparer.Ordinal) && !Writes.Contains(attribute, StringComparer.Ordinal);

        public EffectModuleParam? FindParam(string name) => Params.FirstOrDefault(p => p.Name == name);

        public string ViewTypeName => StructName + "_View";

        public string MethodName => Stage switch
        {
            EffectStage.Init => "init",
            EffectStage.Update => "update",
            _ => "evaluate",
        };

        public string ContextTypeName => Stage switch
        {
            EffectStage.Init => "InitContext",
            EffectStage.Update => "UpdateContext",
            _ => "EvaluateContext",
        };
    }

    /// <summary>モジュールファイルの見出しパーサ(1 行 1 属性の固定文法)。</summary>
    public static class EffectModuleParser
    {
        private static readonly Regex ImportLine = new(@"^\s*import\s+([\w\.]+)\s*;\s*$", RegexOptions.Compiled);
        private static readonly Regex ModuleAttr = new(@"\[\s*EffectModule\s*\(\s*""([^""]+)""\s*\)\s*\]", RegexOptions.Compiled);
        private static readonly Regex MenuAttr = new(@"\[\s*Menu\s*\(\s*""([^""]*)""\s*\)\s*\]", RegexOptions.Compiled);
        private static readonly Regex ReadsAttr = new(@"\[\s*Reads\s*\(\s*""([^""]*)""\s*\)\s*\]", RegexOptions.Compiled);
        private static readonly Regex WritesAttr = new(@"\[\s*Writes\s*\(\s*""([^""]*)""\s*\)\s*\]", RegexOptions.Compiled);
        private static readonly Regex AttributeAttr = new(@"\[\s*ParticleAttribute\s*\(\s*""([^""]*)""\s*,\s*""([^""]*)""\s*\)\s*\]", RegexOptions.Compiled);
        private static readonly Regex StructDecl = new(@"\bstruct\s+(\w+)\s*:\s*([^{]+)\{", RegexOptions.Compiled);
        // [Param] の前後に引数なしの印([LinearColor])を並べてよい: 1 = 前の印、2 = 後の印、3 = 型、4 = 名前、5 = 既定値。
        private static readonly Regex ParamDecl = new(
            @"((?:\[\s*\w+\s*\]\s*)*)\[\s*Param\s*\]\s*((?:\[\s*\w+\s*\]\s*)*)(\w+)\s+(\w+)\s*(?:=\s*([^;]+))?;", RegexOptions.Compiled);
        private static readonly Regex MarkName = new(@"\[\s*(\w+)\s*\]", RegexOptions.Compiled);
        private static readonly Regex Identifier = new(@"^[A-Za-z_]\w*$", RegexOptions.Compiled);

        /// <summary>ファイルを読む。失敗は null(理由は <paramref name="diagnostics"/>)。</summary>
        public static EffectModuleSource? ParseFile(string path, List<EffectDiagnostic> diagnostics)
        {
            string text;
            try
            {
                text = File.ReadAllText(path);
            }
            catch (Exception ex)
            {
                diagnostics.Add(EffectDiagnostic.Error($"モジュールを読めません: {ex.Message}", file: path));
                return null;
            }
            return Parse(text, path, diagnostics);
        }

        public static EffectModuleSource? Parse(string text, string path, List<EffectDiagnostic> diagnostics)
        {
            int errorsBefore = diagnostics.Count(d => d.Severity == EffectDiagnosticSeverity.Error);
            string normalized = text.Replace("\r\n", "\n");
            string[] lines = normalized.Split('\n');

            // import は本文から抜いて翻訳単位の先頭へ集める(行は空行で残す)。
            var imports = new List<string>();
            for (int i = 0; i < lines.Length; i++)
            {
                Match m = ImportLine.Match(lines[i]);
                if (m.Success)
                {
                    string imported = m.Groups[1].Value;
                    if (!IsAllowedImport(imported))
                    {
                        diagnostics.Add(new EffectDiagnostic(
                            EffectDiagnosticSeverity.Error,
                            $"モジュールから import できるのは ZnShaders.Core.* だけです('{imported}')。",
                            Code: "ZFX0003", File: path, Line: i + 1, Column: 1,
                            Hint: "取り決め(ZnShaders.Effects.EffectModule)は自動で見えます。Effect の内部(骨格)や描画パスのモジュールは参照できません。"));
                    }
                    imports.Add(imported);
                    lines[i] = string.Empty;
                }
            }
            string body = string.Join("\n", lines);

            // 見出しの検索はコメントを除いた本文で行う(位置は保つ)。
            string code = StripComments(body);

            Match moduleMatch = ModuleAttr.Match(code);
            if (!moduleMatch.Success)
            {
                diagnostics.Add(EffectDiagnostic.Error(
                    "[EffectModule(\"Id\")] がありません。", file: path, line: 1,
                    hint: "モジュールの struct の直前に [EffectModule(\"MyGame.Name\")](任意で [Menu(\"Category/Name\")])を書いてください。"));
                return null;
            }
            string id = moduleMatch.Groups[1].Value.Trim();
            Match menuMatch = MenuAttr.Match(code);
            string menu = menuMatch.Success ? menuMatch.Groups[1].Value.Trim() : id;

            var reads = new List<string>();
            var writes = new List<string>();
            foreach (Match m in ReadsAttr.Matches(code))
            {
                AddNames(m.Groups[1].Value, reads, path, LineOf(code, m.Index), diagnostics);
            }
            foreach (Match m in WritesAttr.Matches(code))
            {
                AddNames(m.Groups[1].Value, writes, path, LineOf(code, m.Index), diagnostics);
            }

            var declared = new List<EffectDeclaredAttribute>();
            foreach (Match m in AttributeAttr.Matches(code))
            {
                int line = LineOf(code, m.Index);
                string name = m.Groups[1].Value.Trim();
                if (!IsValidAttributeName(name))
                {
                    diagnostics.Add(EffectDiagnostic.Error($"属性名 '{name}' は使えません(英字で始まる識別子。'zfx' で始まる名前は予約)。", file: path, line: line));
                    continue;
                }
                if (!TryParseAttributeType(m.Groups[2].Value.Trim(), out EffectValueType type))
                {
                    diagnostics.Add(EffectDiagnostic.Error(
                        $"属性 '{name}' の型 '{m.Groups[2].Value}' は使えません(float / float2 / float3 / float4 / uint)。", file: path, line: line));
                    continue;
                }
                declared.Add(new EffectDeclaredAttribute(name, type, line));
            }

            // 段階 = [EffectModule] の直後の struct が実装するインターフェース。
            Match structMatch = StructDecl.Match(code, moduleMatch.Index + moduleMatch.Length);
            if (!structMatch.Success)
            {
                diagnostics.Add(EffectDiagnostic.Error("[EffectModule] の後にモジュールの struct がありません。", file: path, line: LineOf(code, moduleMatch.Index)));
                return null;
            }
            string structName = structMatch.Groups[1].Value;
            int structLine = LineOf(code, structMatch.Index);
            string[] bases = structMatch.Groups[2].Value.Split(',', StringSplitOptions.RemoveEmptyEntries | StringSplitOptions.TrimEntries);
            var stages = new List<EffectStage>();
            foreach (string b in bases)
            {
                switch (b)
                {
                    case "IInitModule": stages.Add(EffectStage.Init); break;
                    case "IUpdateModule": stages.Add(EffectStage.Update); break;
                    case "IEvaluateModule": stages.Add(EffectStage.Evaluate); break;
                }
            }
            if (stages.Count != 1)
            {
                diagnostics.Add(EffectDiagnostic.Error(
                    $"struct {structName} は IInitModule / IUpdateModule / IEvaluateModule のどれか 1 つだけを実装してください。",
                    file: path, line: structLine));
                return null;
            }

            var parameters = new List<EffectModuleParam>();
            foreach (Match m in ParamDecl.Matches(code))
            {
                int line = LineOf(code, m.Index);
                string typeName = m.Groups[3].Value;
                string name = m.Groups[4].Value;
                if (!TryParseValueType(typeName, out EffectValueType type))
                {
                    diagnostics.Add(EffectDiagnostic.Error(
                        $"パラメータ '{name}' の型 '{typeName}' は使えません(float〜float4 / int / uint / bool / FloatRamp / ColorRamp / EffectChannel)。",
                        file: path, line: line));
                    continue;
                }
                if (parameters.Any(p => p.Name == name))
                {
                    diagnostics.Add(EffectDiagnostic.Error($"パラメータ '{name}' が重複しています。", file: path, line: line));
                    continue;
                }
                if (!TryParseDisplay(m.Groups[1].Value + m.Groups[2].Value, type, name, path, line, diagnostics, out EffectValueDisplay display))
                {
                    continue;
                }
                Vector4 value = DefaultFor(type);
                if (m.Groups[5].Success)
                {
                    if (type is EffectValueType.FloatRamp or EffectValueType.ColorRamp or EffectValueType.Channel)
                    {
                        diagnostics.Add(EffectDiagnostic.Error($"パラメータ '{name}'({typeName})に既定値は書けません(スタックで編集します)。", file: path, line: line));
                        continue;
                    }
                    if (!TryParseLiteral(m.Groups[5].Value.Trim(), type, out value))
                    {
                        diagnostics.Add(EffectDiagnostic.Error(
                            $"パラメータ '{name}' の既定値 '{m.Groups[5].Value.Trim()}' を読めません(リテラルか {typeName}(…) のリテラルだけ)。",
                            file: path, line: line));
                        continue;
                    }
                }
                parameters.Add(new EffectModuleParam(name, type, value, line, display));
            }

            LintBody(code, path, diagnostics);

            if (diagnostics.Count(d => d.Severity == EffectDiagnosticSeverity.Error) > errorsBefore)
            {
                return null;
            }

            return new EffectModuleSource
            {
                FilePath = path,
                Id = id,
                Menu = menu,
                StructName = structName,
                Stage = stages[0],
                Reads = reads,
                Writes = writes,
                DeclaredAttributes = declared,
                Params = parameters,
                Imports = imports,
                Body = body,
            };
        }

        /// <summary>
        /// ZFX0002: モジュール本文の禁止語(EffectSystem.md §2-4)。モジュールが触れてよいのは p / ctx / [Param] と
        /// 取り決め(EffectModule.slang)の公開 API だけで、資源の直接参照・書き込み可能な資源・スレッド間の共有と同期は使えない
        /// (粒は並べ替え・圧縮・分割されるので、これらを使うとフレームワークの前提 = 粒どうしが独立 が崩れる)。
        /// 予約名(zfx* = 取り決めの中のランタイム専用メンバ、__* = コンパイラ組み込み)と前処理指令も禁止する
        /// — 名前を合成されると、内部 API が見えない翻訳単位での検査(ZFX0003。EffectCompiler)をすり抜けられるため。
        /// シェーダを通さなくても出る(スタック UI・effect.apply の --no-shader でも見える)。
        /// </summary>
        private static void LintBody(string code, string path, List<EffectDiagnostic> diagnostics)
        {
            string[] lines = code.Split('\n');
            for (int i = 0; i < lines.Length; i++)
            {
                if (lines[i].TrimStart().StartsWith('#'))
                {
                    diagnostics.Add(new EffectDiagnostic(
                        EffectDiagnosticSeverity.Error,
                        "モジュールでは前処理指令(#define / #include / #if など)を使えません。",
                        Code: "ZFX0002", File: path, Line: i + 1, Column: lines[i].IndexOf('#') + 1,
                        Hint: "定数は static const に、共通の処理は ZnShaders.Core のモジュールの import か、このファイル内の関数にしてください。"));
                }
            }
            foreach (Match m in ForbiddenInBody.Matches(code))
            {
                int line = 1 + code.AsSpan(0, m.Index).Count('\n');
                int lineStart = code.LastIndexOf('\n', Math.Max(0, m.Index - 1)) + 1;
                string word = m.Value;
                bool reserved = word.StartsWith("zfx", StringComparison.OrdinalIgnoreCase) || word.StartsWith("__", StringComparison.Ordinal);
                bool structural = word is "import" or "implementing" or "module";
                string hint =
                    reserved
                        ? "zfx で始まる名前は取り決めの中のランタイム専用、__ で始まる名前はコンパイラ組み込みです。別の名前にしてください。"
                    : structural
                        ? "import はファイル先頭に 1 行ずつ(import ZnShaders.Core.… だけ)。モジュールは 1 ファイルで完結させてください。"
                    : word == "groupshared" || word.Contains("Barrier", StringComparison.Ordinal)
                        ? "粒は独立に評価されます。粒どうしのやり取りは Channel(ctx.emit / from_channel)で行ってください。"
                    : word.StartsWith("Interlocked", StringComparison.Ordinal)
                        ? "数え上げや集計が要るなら Channel に書いて、受け側の Part で扱ってください。"
                    : "外から値を渡すなら [Param] に、周囲の情報は ctx(scene など)から取ってください。";
                diagnostics.Add(new EffectDiagnostic(
                    EffectDiagnosticSeverity.Error,
                    reserved
                        ? $"'{word}' は予約名です(モジュールでは使えません)。"
                        : $"モジュールでは '{word}' を使えません(参照できるのは p / ctx / [Param] だけ)。",
                    Code: "ZFX0002",
                    File: path,
                    Line: line,
                    Column: m.Index - lineStart + 1,
                    Hint: hint));
            }
        }

        private static readonly Regex ForbiddenInBody = new(
            @"\b(DescriptorHandle|ResourceDescriptorHeap|SamplerDescriptorHeap|RW[A-Z]\w*|RasterizerOrdered\w+|AppendStructuredBuffer|ConsumeStructuredBuffer|groupshared|Interlocked\w+|\w*MemoryBarrier\w*|(?i:zfx)\w*|__\w+|spirv_asm|import|implementing|module)\b",
            RegexOptions.CultureInvariant);

        /// <summary>
        /// モジュールが import してよいモジュール(ZnShaders.Core.* = 数学・乱数・色などの純関数)。取り決め自体は生成コードが入れる。
        /// Effect の骨格(ZnShaders.Effects.EffectSimulation)などランタイム内部は不可(ZFX0003)。
        /// </summary>
        public static bool IsAllowedImport(string name) =>
            name.StartsWith("ZnShaders.Core.", StringComparison.Ordinal) && name.Length > "ZnShaders.Core.".Length;

        public static bool IsValidAttributeName(string name) =>
            Identifier.IsMatch(name) && !name.StartsWith("zfx", StringComparison.OrdinalIgnoreCase);

        public static bool TryParseValueType(string name, out EffectValueType type)
        {
            switch (name)
            {
                case "float": type = EffectValueType.Float; return true;
                case "float2": type = EffectValueType.Float2; return true;
                case "float3": type = EffectValueType.Float3; return true;
                case "float4": type = EffectValueType.Float4; return true;
                case "int": type = EffectValueType.Int; return true;
                case "uint": type = EffectValueType.Uint; return true;
                case "bool": type = EffectValueType.Bool; return true;
                case "FloatRamp": type = EffectValueType.FloatRamp; return true;
                case "ColorRamp": type = EffectValueType.ColorRamp; return true;
                case "EffectChannel": type = EffectValueType.Channel; return true;
                default: type = default; return false;
            }
        }

        public static bool TryParseAttributeType(string name, out EffectValueType type) =>
            TryParseValueType(name, out type) && EffectTypes.IsAttributeType(type);

        /// <summary>型の既定値(ランプは「定数 1 / 白」)。</summary>
        public static Vector4 DefaultFor(EffectValueType type) => type switch
        {
            EffectValueType.FloatRamp => new Vector4(1f, 0f, 0f, 0f),
            EffectValueType.ColorRamp => new Vector4(1f, 1f, 1f, 1f),
            _ => default,
        };

        /// <summary>リテラル(<c>1.0</c> / <c>-9.8</c> / <c>2u</c> / <c>true</c> / <c>float3(0, -9.8, 0)</c> / <c>float3(1)</c>)を読む。</summary>
        /// <summary>
        /// <c>[Param]</c> に並んだ印を読む。知っている印は <c>[LinearColor]</c> だけ(float3 / float4)。
        /// 知らない印・型に合わない印・重なった印はエラー(黙って無視しない)。
        /// </summary>
        private static bool TryParseDisplay(string marks, EffectValueType type, string name, string path, int line,
            List<EffectDiagnostic> diagnostics, out EffectValueDisplay display)
        {
            display = EffectValueDisplay.Value;
            foreach (Match mark in MarkName.Matches(marks))
            {
                EffectValueDisplay? next = mark.Groups[1].Value switch
                {
                    "LinearColor" => EffectValueDisplay.LinearColor,
                    _ => null,
                };
                if (next == null)
                {
                    diagnostics.Add(EffectDiagnostic.Error(
                        $"パラメータ '{name}' の印 [{mark.Groups[1].Value}] は使えません([LinearColor] だけ)。", file: path, line: line));
                    return false;
                }
                if (display != EffectValueDisplay.Value)
                {
                    diagnostics.Add(EffectDiagnostic.Error($"パラメータ '{name}' に印が重なっています。", file: path, line: line));
                    return false;
                }
                if (type is not (EffectValueType.Float3 or EffectValueType.Float4))
                {
                    diagnostics.Add(EffectDiagnostic.Error(
                        $"パラメータ '{name}' の [{mark.Groups[1].Value}] は float3 / float4 だけに付けられます。", file: path, line: line,
                        hint: "ColorRamp は印なしで色のグラデーションとして編集されます。"));
                    return false;
                }
                display = next.Value;
            }
            return true;
        }

        public static bool TryParseLiteral(string text, EffectValueType type, out Vector4 value)
        {
            value = default;
            int components = EffectTypes.ComponentCount(type);
            if (type == EffectValueType.Bool)
            {
                if (text == "true") { value = new Vector4(1f, 0f, 0f, 0f); return true; }
                if (text == "false") { value = default; return true; }
                return false;
            }

            string inner = text;
            if (components > 1)
            {
                string prefix = EffectTypes.SlangName(type) + "(";
                if (!text.StartsWith(prefix, StringComparison.Ordinal) || !text.EndsWith(')'))
                {
                    return false;
                }
                inner = text.Substring(prefix.Length, text.Length - prefix.Length - 1);
            }
            string[] parts = inner.Split(',', StringSplitOptions.TrimEntries);
            if (parts.Length != 1 && parts.Length != components)
            {
                return false;
            }
            for (int i = 0; i < components; i++)
            {
                string token = parts[parts.Length == 1 ? 0 : i].TrimEnd('f', 'F', 'u', 'U');
                if (!float.TryParse(token, NumberStyles.Float, CultureInfo.InvariantCulture, out float f))
                {
                    return false;
                }
                value[i] = f;
            }
            return true;
        }

        private static void AddNames(string list, List<string> into, string path, int line, List<EffectDiagnostic> diagnostics)
        {
            foreach (string raw in list.Split(',', StringSplitOptions.RemoveEmptyEntries | StringSplitOptions.TrimEntries))
            {
                if (!Identifier.IsMatch(raw))
                {
                    diagnostics.Add(EffectDiagnostic.Error($"属性名 '{raw}' は識別子ではありません。", file: path, line: line));
                    continue;
                }
                if (!into.Contains(raw, StringComparer.Ordinal))
                {
                    into.Add(raw);
                }
            }
        }

        private static int LineOf(string text, int index)
        {
            int line = 1;
            for (int i = 0; i < index && i < text.Length; i++)
            {
                if (text[i] == '\n')
                {
                    line++;
                }
            }
            return line;
        }

        /// <summary>// と /* */ を空白に置き換える(改行と文字位置は保つ。文字列リテラル内は残す)。</summary>
        internal static string StripComments(string text)
        {
            var chars = text.ToCharArray();
            bool inString = false;
            for (int i = 0; i < chars.Length; i++)
            {
                char c = chars[i];
                if (inString)
                {
                    if (c == '\\') { i++; continue; }
                    if (c == '"') { inString = false; }
                    continue;
                }
                if (c == '"') { inString = true; continue; }
                if (c == '/' && i + 1 < chars.Length && chars[i + 1] == '/')
                {
                    while (i < chars.Length && chars[i] != '\n') { chars[i] = ' '; i++; }
                    continue;
                }
                if (c == '/' && i + 1 < chars.Length && chars[i + 1] == '*')
                {
                    while (i < chars.Length && !(chars[i] == '*' && i + 1 < chars.Length && chars[i + 1] == '/'))
                    {
                        if (chars[i] != '\n') { chars[i] = ' '; }
                        i++;
                    }
                    if (i < chars.Length) { chars[i] = ' '; }
                    if (i + 1 < chars.Length) { chars[i + 1] = ' '; i++; }
                }
            }
            return new string(chars);
        }
    }
}
