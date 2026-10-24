using System;
using System.Collections.Generic;
using System.Linq;
using System.Text.RegularExpressions;
using System.Threading.Tasks;
using ZenEditor.Core.Assets;
using ZenEditor.Effect.Modules;
using ZenEditor.Mathematics;

namespace ZenEditor.Effect.Compile
{
    public sealed class EffectCompileOptions
    {
        /// <summary>false なら解析とコード生成まで(シェーダコンパイラを呼ばない)。</summary>
        public bool CompileShaders { get; init; } = true;

        /// <summary>取り消し(エディタのライブプレビューが古い cook を打ち切る)。コンパイラのプロセスも止める。</summary>
        public System.Threading.CancellationToken CancellationToken { get; init; }

        /// <summary>参照先 Effect の引き方(EffectSystem.md §1-1)。null で参照があればエラー(黙って飛ばさない)。</summary>
        public EffectReferenceResolver? ResolveReference { get; init; }

        /// <summary>コンパイルする Effect 自身の AssetId(自分自身の参照を見つける。空なら調べない)。</summary>
        public AssetId SelfId { get; init; }
    }

    /// <summary>Part 1 つの結果。</summary>
    public sealed class EffectPartCompileResult
    {
        public required EffectPartPlan Plan { get; init; }
        public required EffectGeneratedSource Source { get; init; }

        /// <summary>参照から展開した Part の置き場所(直接の Part は null)。</summary>
        public EffectReferencePlacement? Placement { get; init; }

        /// <summary>エントリ名 → DXIL(Update / Init / Evaluate)。コンパイルしていない・失敗した分は無い。</summary>
        public Dictionary<string, byte[]> Kernels { get; } = new(StringComparer.Ordinal);

        /// <summary>表示・統計用の名前(参照から展開した Part は「参照名/Part 名」)。</summary>
        public string DisplayName => Placement != null ? $"{Placement.Reference.Name}/{Plan.Part.Name}" : Plan.Part.Name;
    }

    public sealed class EffectCompileResult
    {
        public List<EffectPartCompileResult> Parts { get; } = new();

        public List<EffectDiagnostic> Diagnostics { get; } = new();

        public bool HasErrors => Diagnostics.Any(d => d.Severity == EffectDiagnosticSeverity.Error);

        /// <summary>親 Effect の Input(ゲームへ公開する窓口)。参照先の Input はここに出ない。</summary>
        public List<EffectInputPlan> Inputs { get; } = new();

        /// <summary>Input 領域全体(親 + 参照ごとのブロック)のバイト数と初期内容。</summary>
        public int InputBlockBytes { get; set; } = 16;

        public byte[] InputInitial { get; set; } = new byte[16];

        /// <summary>親の Input → 参照の Input ブロックへの写し(型が同じものだけ)。</summary>
        public List<EffectInputCopy> InputCopies { get; } = new();

        /// <summary>Channel の総数(親 + 参照ごとに分離した分)。</summary>
        public int ChannelCount { get; set; }

        /// <summary>Channel の表示名(番号順。参照の分は「参照名/Channel 名」)。</summary>
        public List<string> ChannelNames { get; } = new();

        /// <summary>固定 bounds(親の bounds と、参照先の bounds を配置で変換した AABB の和。Effect ローカル)。</summary>
        public Vector3 BoundsMin { get; set; }

        public Vector3 BoundsMax { get; set; }

        /// <summary>展開した参照先(マテリアルの Hard import を集める)。</summary>
        public List<EffectAsset> ReferencedEffects { get; } = new();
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

            CheckInputDefaults(asset, result.Diagnostics, prefix: string.Empty);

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

            // Input 領域・Channel・bounds(親の分)。参照はこの後ろへ足す(EffectSystem.md §1-1)。
            var scratch = new List<EffectDiagnostic>(); // 配置だけ欲しい(診断は Part の解析で出し済み)
            result.Inputs.AddRange(EffectPartAnalyzer.LayoutInputs(asset, scratch));
            int inputCursor = result.Inputs.Count * 16;
            var initial = new List<byte>(new byte[inputCursor]);
            foreach (EffectInputPlan input in result.Inputs)
            {
                WriteInputSlot(initial, input.Offset, input.Input.Type, input.Input.Default);
            }
            result.ChannelNames.AddRange(EffectPartAnalyzer.LayoutChannels(asset, scratch));
            int channelCursor = result.ChannelNames.Count;
            Vector3 boundsMin = asset.BoundsMin, boundsMax = asset.BoundsMax;

            var referenceIds = new HashSet<Guid>();
            foreach (EffectReference reference in asset.References)
            {
                if (!referenceIds.Add(reference.Id))
                {
                    result.Diagnostics.Add(EffectDiagnostic.Error($"参照 '{reference.Name}' の Id が重複しています。"));
                }
                if (!reference.Enabled)
                {
                    continue;
                }
                int diagnosticsBefore = result.Diagnostics.Count;
                ExpandReference(asset, reference, options, result, initial, ref inputCursor, ref channelCursor, ref boundsMin, ref boundsMax);
                for (int i = diagnosticsBefore; i < result.Diagnostics.Count; i++)
                {
                    result.Diagnostics[i] = result.Diagnostics[i] with { Reference = reference.Id }; // スタックの参照行へ戻す
                }
            }

            if (channelCursor > EffectPartAnalyzer.MaxChannels)
            {
                result.Diagnostics.Add(EffectDiagnostic.Error(
                    $"Channel が合計 {channelCursor} 本あります(上限 {EffectPartAnalyzer.MaxChannels} 本)。参照先の Channel は参照ごとに別の Channel になります。",
                    hint: "Channel を使う参照先を減らすか、参照先の Channel をまとめてください。"));
            }
            result.ChannelCount = channelCursor;
            result.InputBlockBytes = Math.Max(inputCursor, 16);
            while (initial.Count < result.InputBlockBytes)
            {
                initial.Add(0);
            }
            result.InputInitial = initial.ToArray();
            result.BoundsMin = boundsMin;
            result.BoundsMax = boundsMax;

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
            // 同じ参照先を何度参照しても生成ソースは同じ = コンパイルは 1 回(結果を共有する)。
            var unique = new Dictionary<(string Text, string Entry), int>();
            var uniqueJobs = new List<int>();
            var jobToUnique = new int[jobs.Count];
            for (int i = 0; i < jobs.Count; i++)
            {
                var key = (jobs[i].Source.Text, jobs[i].Entry);
                if (!unique.TryGetValue(key, out int u))
                {
                    u = uniqueJobs.Count;
                    unique.Add(key, u);
                    uniqueJobs.Add(i);
                }
                jobToUnique[i] = u;
            }
            var uniqueOutputs = new EffectShaderOutput[uniqueJobs.Count];
            Parallel.For(0, uniqueJobs.Count, new ParallelOptions { CancellationToken = options.CancellationToken }, u =>
            {
                (_, string entry, EffectGeneratedSource source) = jobs[uniqueJobs[u]];
                uniqueOutputs[u] = _shaderCompiler.Compile(source.Text, source.VirtualPath, entry, options.CancellationToken);
            });
            var outputs = new EffectShaderOutput[jobs.Count];
            for (int i = 0; i < jobs.Count; i++)
            {
                outputs[i] = uniqueOutputs[jobToUnique[i]];
            }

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

        /// <summary>
        /// 参照 1 つを展開する(EffectSystem.md §1-1): 参照先の Part を、参照先のレイアウトのまま(Input は相対オフセット、
        /// Channel は番号をずらすだけ)解析・生成して足す。生成ソースは参照先を単独でコンパイルしたときと同じになる
        /// (= 同じ参照先を何度参照してもカーネルは 1 組)。参照ごとに違うのは Part 定数(配置・seed の salt・Input の先頭)だけ。
        /// </summary>
        private void ExpandReference(
            EffectAsset asset, EffectReference reference, EffectCompileOptions options, EffectCompileResult result,
            List<byte> initial, ref int inputCursor, ref int channelCursor, ref Vector3 boundsMin, ref Vector3 boundsMax)
        {
            string where = $"参照 '{reference.Name}'";
            if (!reference.Effect.IsValid)
            {
                result.Diagnostics.Add(EffectDiagnostic.Error($"{where}: 参照先の Effect が設定されていません。"));
                return;
            }
            if (options.SelfId.IsValid && reference.Effect == options.SelfId)
            {
                result.Diagnostics.Add(new EffectDiagnostic(EffectDiagnosticSeverity.Error,
                    $"{where}: 自分自身は参照できません。", Code: "ZFX0010"));
                return;
            }
            if (options.ResolveReference == null)
            {
                result.Diagnostics.Add(EffectDiagnostic.Error(
                    $"{where}: この経路では参照先を読めません(参照の解決が渡されていません)。",
                    hint: "エディタ・zen cook・zen effect compile は参照を解決します。"));
                return;
            }
            EffectReferenceTarget? target = options.ResolveReference(reference.Effect);
            if (target == null)
            {
                result.Diagnostics.Add(EffectDiagnostic.Error(
                    $"{where}: 参照先の Effect {reference.Effect} が見つかりません(削除された・Effect ではない)。"));
                return;
            }
            EffectAsset child = target.Asset;
            child.EnsureShape();
            if (child.References.Any(r => r.Enabled))
            {
                result.Diagnostics.Add(new EffectDiagnostic(EffectDiagnosticSeverity.Error,
                    $"{where}: 参照先 '{target.Name}' がさらに別の Effect を参照しています。参照は 1 段までです。", Code: "ZFX0010",
                    Hint: "参照先の参照を「切り離して編集」でインラインにするか、参照先を直接並べてください。"));
                return;
            }
            if (!float.IsFinite(reference.Scale) || reference.Scale <= 0f)
            {
                result.Diagnostics.Add(EffectDiagnostic.Error($"{where}: スケール {reference.Scale} は正の値にしてください。"));
                return;
            }

            var childDiagnostics = new List<EffectDiagnostic>();
            CheckInputDefaults(child, childDiagnostics, prefix: string.Empty);

            // ---- Input ブロック(参照先のレイアウトのまま、親の後ろに置く)----
            var scratch = new List<EffectDiagnostic>();
            List<EffectInputPlan> childInputs = EffectPartAnalyzer.LayoutInputs(child, scratch);
            int inputBase = inputCursor;
            inputCursor += childInputs.Count * 16;
            while (initial.Count < inputCursor)
            {
                initial.Add(0);
            }
            foreach (EffectInputPlan input in childInputs)
            {
                WriteInputSlot(initial, inputBase + input.Offset, input.Input.Type, input.Input.Default);
            }
            var bound = new HashSet<string>(StringComparer.Ordinal);
            foreach (EffectReferenceInput binding in reference.Inputs)
            {
                if (!bound.Add(binding.Name))
                {
                    result.Diagnostics.Add(EffectDiagnostic.Error($"{where}: Input '{binding.Name}' の結び付けが重複しています。"));
                    continue;
                }
                EffectInputPlan? slot = childInputs.FirstOrDefault(i => i.Input.Name == binding.Name);
                if (slot == null)
                {
                    result.Diagnostics.Add(EffectDiagnostic.Warning(
                        $"{where}: 参照先 '{target.Name}' に Input '{binding.Name}' がありません(結び付けを無視します)。"));
                    continue;
                }
                int destination = inputBase + slot.Offset;
                switch (binding.Source)
                {
                    case EffectReferenceInputSource.Constant:
                        if (EffectTypes.CheckExactInteger(slot.Input.Type, binding.Value) is { } problem)
                        {
                            result.Diagnostics.Add(new EffectDiagnostic(EffectDiagnosticSeverity.Error,
                                $"{where}: Input '{binding.Name}' の値: {problem}", Code: "ZFX0004", Hint: EffectTypes.ExactIntegerHint));
                            continue;
                        }
                        WriteInputSlot(initial, destination, slot.Input.Type, binding.Value);
                        break;
                    case EffectReferenceInputSource.Input:
                    {
                        EffectInputPlan? parent = result.Inputs.FirstOrDefault(i => i.Input.Name == binding.Input);
                        if (parent == null)
                        {
                            result.Diagnostics.Add(EffectDiagnostic.Error(
                                $"{where}: Input '{binding.Name}' に結び付けた親の Input '{binding.Input}' がありません。",
                                hint: "Effect の Inputs に同じ名前を足すか、定数にしてください。"));
                            continue;
                        }
                        if (parent.Input.Type != slot.Input.Type)
                        {
                            result.Diagnostics.Add(EffectDiagnostic.Error(
                                $"{where}: Input '{binding.Name}'({EffectTypes.AccessorSuffix(slot.Input.Type)})に親の Input '{binding.Input}'" +
                                $"({EffectTypes.AccessorSuffix(parent.Input.Type)})は結び付けられません(型が同じものだけ)。"));
                            continue;
                        }
                        WriteInputSlot(initial, destination, parent.Input.Type, parent.Input.Default);
                        result.InputCopies.Add(new EffectInputCopy((uint)parent.Offset, (uint)destination));
                        break;
                    }
                }
            }

            // ---- Channel(参照ごとに分離: 番号を親と先の参照の後ろへずらす)----
            int channelBase = channelCursor;
            List<string> childChannelNames = EffectPartAnalyzer.LayoutChannels(child, scratch);
            int childChannels = childChannelNames.Count;
            channelCursor += childChannels;
            result.ChannelNames.AddRange(childChannelNames.Select(c => $"{reference.Name}/{c}"));
            if (childChannels > 0 && (child.ChannelCapacity != asset.ChannelCapacity || child.MaxGeneration != asset.MaxGeneration))
            {
                result.Diagnostics.Add(EffectDiagnostic.Warning(
                    $"{where}: 参照先の Channel の容量 / 世代の上限({child.ChannelCapacity} / {child.MaxGeneration})は使わず、" +
                    $"この Effect の値({asset.ChannelCapacity} / {asset.MaxGeneration})で動きます。"));
            }

            // ---- Part ----
            uint salt = EffectPartAnalyzer.SaltOf(reference.Id);
            var placement = new EffectReferencePlacement
            {
                Reference = reference,
                EffectName = target.Name,
                SeedSalt = salt != 0 ? salt : 1u, // 0 = 直接の Part(salt なし)と区別する
                InputBase = (uint)inputBase,
                LocalToParent = reference.LocalToParent(),
            };
            bool any = false;
            foreach (EffectPart part in child.Parts)
            {
                if (!part.Enabled)
                {
                    continue;
                }
                any = true;
                EffectPartPlan? plan = EffectPartAnalyzer.Analyze(child, part, _library, childDiagnostics, channelBase);
                if (plan == null)
                {
                    continue;
                }
                EffectGeneratedSource source = EffectCodeGenerator.Generate(plan, target.Name);
                result.Parts.Add(new EffectPartCompileResult { Plan = plan, Source = source, Placement = placement });
            }
            if (!any)
            {
                result.Diagnostics.Add(EffectDiagnostic.Warning($"{where}: 参照先 '{target.Name}' に有効な Part がありません。"));
            }
            foreach (EffectDiagnostic d in childDiagnostics)
            {
                result.Diagnostics.Add(d with { Message = $"{where}({target.Name}): {d.Message}" });
            }

            // ---- bounds(参照先の bounds を配置で変換した AABB)----
            Vector3 lo = child.BoundsMin, hi = child.BoundsMax;
            for (int corner = 0; corner < 8; corner++)
            {
                var p = new Vector3((corner & 1) != 0 ? hi.X : lo.X, (corner & 2) != 0 ? hi.Y : lo.Y, (corner & 4) != 0 ? hi.Z : lo.Z);
                Vector3 q = placement.LocalToParent.TransformPoint(p);
                boundsMin = new Vector3(Math.Min(boundsMin.X, q.X), Math.Min(boundsMin.Y, q.Y), Math.Min(boundsMin.Z, q.Z));
                boundsMax = new Vector3(Math.Max(boundsMax.X, q.X), Math.Max(boundsMax.Y, q.Y), Math.Max(boundsMax.Z, q.Z));
            }
            result.ReferencedEffects.Add(child);
        }

        private static void CheckInputDefaults(EffectAsset asset, List<EffectDiagnostic> diagnostics, string prefix)
        {
            foreach (EffectInput input in asset.Inputs)
            {
                if (EffectTypes.CheckExactInteger(input.Type, input.Default) is { } problem)
                {
                    diagnostics.Add(new EffectDiagnostic(EffectDiagnosticSeverity.Error,
                        $"{prefix}Input '{input.Name}' の既定値: {problem}", Code: "ZFX0004", Hint: EffectTypes.ExactIntegerHint));
                }
                if (input.Display != EffectValueDisplay.Value && input.Type is not (EffectValueType.Float3 or EffectValueType.Float4))
                {
                    diagnostics.Add(EffectDiagnostic.Warning(
                        $"{prefix}Input '{input.Name}' の色表示は float3 / float4 だけです(数値の欄で表示します)。"));
                }
            }
        }

        /// <summary>
        /// Input の 16B スロットの中身(ランタイムの Input 既定値と同じ形: float 系は 4 成分、int は先頭を int、
        /// uint / bool は先頭を 0 以上の整数)。
        /// </summary>
        private static void WriteInputSlot(List<byte> into, int offset, EffectValueType type, Vector4 value)
        {
            Span<byte> slot = stackalloc byte[16];
            slot.Clear();
            switch (type)
            {
                case EffectValueType.Float:
                case EffectValueType.Float2:
                case EffectValueType.Float3:
                case EffectValueType.Float4:
                    BitConverter.TryWriteBytes(slot[0..], value.X);
                    BitConverter.TryWriteBytes(slot[4..], value.Y);
                    BitConverter.TryWriteBytes(slot[8..], value.Z);
                    BitConverter.TryWriteBytes(slot[12..], value.W);
                    break;
                case EffectValueType.Int:
                    BitConverter.TryWriteBytes(slot, (int)value.X);
                    break;
                default:
                    BitConverter.TryWriteBytes(slot, (uint)(value.X > 0f ? value.X : 0f));
                    break;
            }
            for (int i = 0; i < 16; i++)
            {
                into[offset + i] = slot[i];
            }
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
