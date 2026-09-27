using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Text.RegularExpressions;
using ZenEditor.Effect.Modules;
using ZenEditor.Mathematics;

namespace ZenEditor.Effect.Compile
{
    /// <summary>
    /// Part を解析する: モジュールの解決 → パラメータの値の取り方 → 属性の分類(Birth / State / Display / Constant)→
    /// SoA レイアウト → パラメータ領域。v0 は保存を保守的にする(Birth と State はすべて保存。EffectSystem.md §2-2)。
    /// </summary>
    public static class EffectPartAnalyzer
    {
        private static readonly Regex Identifier = new(@"^[A-Za-z_]\w*$", RegexOptions.Compiled);

        /// <summary>乱数範囲パラメータの stream 帯域(モジュール自身の ctx.random(0..) と重ならない)。</summary>
        public const uint ParamRandomStreamBase = 0x7F000000u;

        /// <param name="channelBase">
        /// この Effect の Channel 番号の始まり(参照から展開する Part = 親と先に並んだ参照の Channel の後ろ。EffectSystem.md §1-1)。
        /// 番号はパラメータ領域に入るだけで、生成コードは変わらない。
        /// </param>
        public static EffectPartPlan? Analyze(
            EffectAsset asset, EffectPart part, EffectModuleLibrary library, List<EffectDiagnostic> diagnostics, int channelBase = 0)
        {
            int errorsBefore = CountErrors(diagnostics);
            Guid partId = part.Id;

            int capacity = part.Capacity;
            if (capacity < 1 || capacity > EffectPart.MaxCapacity)
            {
                diagnostics.Add(EffectDiagnostic.Error(
                    $"Part '{part.Name}' の容量 {capacity} は範囲外です(1〜{EffectPart.MaxCapacity})。", part: partId));
                capacity = Math.Clamp(capacity, 1, EffectPart.MaxCapacity);
            }

            List<EffectInputPlan> inputs = LayoutInputs(asset, diagnostics);
            List<string> channels = LayoutChannels(asset, diagnostics);
            if (channelBase > 0)
            {
                // 前に並ぶ Channel の分だけ番号をずらす(名前が識別子にならない詰め物なので、名前で引いても当たらない)。
                channels.InsertRange(0, Enumerable.Repeat("\0", channelBase));
            }
            var blob = new BlobWriter();
            WriteSpawnerTable(part, channels, blob, diagnostics);

            // ---- モジュール ----
            var namespaces = new Dictionary<string, string>(StringComparer.Ordinal);
            var modules = new List<EffectModulePlan>();
            var capturedInputs = new SortedSet<string>(StringComparer.Ordinal);
            foreach (EffectModuleInstance instance in part.Behavior)
            {
                if (!instance.Enabled)
                {
                    continue;
                }
                if (!library.TryGet(instance.Module, out EffectModuleSource source))
                {
                    diagnostics.Add(EffectDiagnostic.Error(
                        $"モジュール '{instance.Module}' が見つかりません。", part: partId, module: instance.Id,
                        hint: "id は .slang の [EffectModule(\"Id\")] の引数です。ファイルが Effects/Modules の下にあるか確認してください。"));
                    continue;
                }
                if (!namespaces.TryGetValue(source.Id, out string? ns))
                {
                    ns = $"zfx_m{namespaces.Count}";
                    namespaces.Add(source.Id, ns);
                }

                foreach (EffectParamValue value in instance.Params)
                {
                    if (source.FindParam(value.Name) == null)
                    {
                        diagnostics.Add(EffectDiagnostic.Warning(
                            $"{source.Id} に無いパラメータ '{value.Name}' の値は無視します(モジュール側で名前が変わった可能性)。",
                            file: source.FilePath, part: partId, module: instance.Id));
                    }
                }

                var paramPlans = new List<EffectParamPlan>();
                uint paramIndex = 0;
                foreach (EffectModuleParam param in source.Params)
                {
                    EffectParamValue? value = instance.Params.FirstOrDefault(v => v.Name == param.Name);
                    EffectParamPlan? plan = PlanParam(
                        param, value, source, instance, partId, inputs, channels, blob, paramIndex++, diagnostics);
                    if (plan == null)
                    {
                        continue;
                    }
                    if (plan.ReadsCapturedInput && plan.Input != null)
                    {
                        capturedInputs.Add(plan.Input.Input.Name);
                    }
                    paramPlans.Add(plan);
                }

                modules.Add(new EffectModulePlan
                {
                    Instance = instance,
                    Source = source,
                    Namespace = ns,
                    Salt = SaltOf(instance.Id),
                    Params = paramPlans,
                });
            }

            // ---- Renderer(EffectSystem.md §3-2)----
            List<EffectRenderer> meshRenderers = part.Renderers.Where(r => r.Enabled && r.Kind == EffectRendererKind.Mesh).ToList();
            if (meshRenderers.Count > EffectLayoutConstants.MaxMeshRenderersPerPart)
            {
                diagnostics.Add(new EffectDiagnostic(EffectDiagnosticSeverity.Error,
                    $"Part '{part.Name}': Mesh Renderer は 1 つの Part に {EffectLayoutConstants.MaxMeshRenderersPerPart} つまでです({meshRenderers.Count} つ)。",
                    Part: partId, Code: "ZFX0011", Hint: "使わないものを無効にするか、Part を分けてください。"));
            }
            foreach (EffectRenderer renderer in meshRenderers.Where(r => !r.Mesh.IsValid))
            {
                diagnostics.Add(EffectDiagnostic.Warning($"Part '{part.Name}': Mesh Renderer にメッシュがありません(何も描きません)。", part: partId));
            }
            if (part.Renderers.Any(r => r.Enabled && r.Kind == EffectRendererKind.Ribbon) && capacity > EffectLayoutConstants.MaxRibbonCapacity)
            {
                diagnostics.Add(new EffectDiagnostic(EffectDiagnosticSeverity.Error,
                    $"Part '{part.Name}': Ribbon Renderer のある Part の粒は {EffectLayoutConstants.MaxRibbonCapacity} までです(capacity = {capacity})。",
                    Part: partId, Code: "ZFX0012", Hint: "capacity を減らすか、帯を別の Part にしてください(並べ替えを 1 グループで行うため)。"));
            }

            // ---- 属性 ----
            Dictionary<string, EffectAttributeDef> defs = CollectDefinitions(library, modules, partId, diagnostics);
            List<EffectAttributePlan> attributes = ClassifyAttributes(part, modules, defs, inputs, capturedInputs, partId, diagnostics);
            // FromChannel で生まれる粒は、きっかけのイベントの世代を持つ(その粒が書くイベントは +1。§4)。
            bool hasGeneration = part.Spawn.Any(s => s.Enabled && s.Kind == EffectSpawnerKind.FromChannel);
            if (hasGeneration)
            {
                attributes.Add(new EffectAttributePlan
                {
                    Def = new EffectAttributeDef(GenerationAttribute, EffectValueType.Uint, default, FrameworkManaged: true,
                        Description: "イベントの世代(FromChannel で生まれた粒)"),
                    Class = EffectAttributeClass.Birth,
                });
            }

            if (CountErrors(diagnostics) > errorsBefore)
            {
                return null;
            }

            // ---- レイアウト(SoA。属性ごとの先頭は 16B 境界)----
            int particleBytes = 0;
            foreach (EffectAttributePlan a in attributes.Where(a => a.Class is EffectAttributeClass.Birth or EffectAttributeClass.State))
            {
                a.StoredOffset = particleBytes;
                particleBytes = Align16(particleBytes + a.ElementSize * capacity);
            }
            int displayBytes = 0;
            foreach (string name in EffectStandardAttributes.RendererAttributes(part))
            {
                EffectAttributePlan a = attributes.First(x => x.Name == name);
                a.DisplayOffset = displayBytes;
                displayBytes = Align16(displayBytes + a.ElementSize * capacity);
            }

            return new EffectPartPlan
            {
                Part = part,
                Capacity = capacity,
                Modules = modules,
                Attributes = attributes,
                Inputs = inputs,
                ParticleBufferBytes = Math.Max(particleBytes, 16),
                DisplayBufferBytes = Math.Max(displayBytes, 16),
                ParamBlob = blob.ToArray(),
                InputBlockBytes = Math.Max(inputs.Count * 16, 16),
                Channels = channels,
                HasGeneration = hasGeneration,
            };
        }

        // -----------------------------------------------------------------------------------------

        internal static List<EffectInputPlan> LayoutInputs(EffectAsset asset, List<EffectDiagnostic> diagnostics)
        {
            var list = new List<EffectInputPlan>();
            var seen = new HashSet<string>(StringComparer.Ordinal);
            foreach (EffectInput input in asset.Inputs)
            {
                if (!Identifier.IsMatch(input.Name) || input.Name.StartsWith("zfx", StringComparison.OrdinalIgnoreCase))
                {
                    diagnostics.Add(EffectDiagnostic.Error($"Input 名 '{input.Name}' は使えません(英字で始まる識別子)。"));
                    continue;
                }
                if (!seen.Add(input.Name))
                {
                    diagnostics.Add(EffectDiagnostic.Error($"Input '{input.Name}' が重複しています。"));
                    continue;
                }
                if (EffectTypes.IsRamp(input.Type))
                {
                    diagnostics.Add(EffectDiagnostic.Error($"Input '{input.Name}' にランプ型は使えません。"));
                    continue;
                }
                list.Add(new EffectInputPlan(input, list.Count * 16));
            }
            return list;
        }

        /// <summary>FromChannel で生まれた粒の世代を持つ隠し属性。</summary>
        public const string GenerationAttribute = "zfxGeneration";

        public const int MaxChannels = 16;

        internal static List<string> LayoutChannels(EffectAsset asset, List<EffectDiagnostic> diagnostics)
        {
            var list = new List<string>();
            foreach (EffectChannelDef channel in asset.Channels)
            {
                if (!Identifier.IsMatch(channel.Name))
                {
                    diagnostics.Add(EffectDiagnostic.Error($"Channel 名 '{channel.Name}' は使えません(英字で始まる識別子)。"));
                    continue;
                }
                if (list.Contains(channel.Name, StringComparer.Ordinal))
                {
                    diagnostics.Add(EffectDiagnostic.Error($"Channel '{channel.Name}' が重複しています。"));
                    continue;
                }
                list.Add(channel.Name);
            }
            if (list.Count > MaxChannels)
            {
                diagnostics.Add(EffectDiagnostic.Error($"Channel は {MaxChannels} 本までです({list.Count} 本)。"));
            }
            if (list.Count > 0 && (asset.ChannelCapacity < 1 || asset.ChannelCapacity > 65536))
            {
                diagnostics.Add(EffectDiagnostic.Error($"Channel の容量 {asset.ChannelCapacity} は範囲外です(1〜65536)。"));
            }
            return list;
        }

        private static void WriteSpawnerTable(EffectPart part, List<string> channels, BlobWriter blob, List<EffectDiagnostic> diagnostics)
        {
            List<EffectSpawner> enabled = part.Spawn.Where(s => s.Enabled).ToList();
            if (enabled.Count > EffectLayoutConstants.MaxSpawners)
            {
                diagnostics.Add(EffectDiagnostic.Error(
                    $"Part '{part.Name}' の Spawn は {EffectLayoutConstants.MaxSpawners} 個までです(有効 {enabled.Count} 個)。", part: part.Id));
                enabled = enabled.Take(EffectLayoutConstants.MaxSpawners).ToList();
            }
            if (enabled.Count == 0)
            {
                diagnostics.Add(EffectDiagnostic.Warning($"Part '{part.Name}' に有効な Spawn がありません(粒が生まれません)。", part: part.Id));
            }

            blob.WriteUint((uint)enabled.Count);
            blob.Align(16);
            for (int i = 0; i < EffectLayoutConstants.MaxSpawners; i++)
            {
                if (i >= enabled.Count)
                {
                    for (int w = 0; w < EffectLayoutConstants.SpawnerWords; w++) { blob.WriteUint(0); }
                    continue;
                }
                EffectSpawner s = enabled[i];
                blob.WriteUint((uint)s.Kind);
                switch (s.Kind)
                {
                    case EffectSpawnerKind.Rate:
                        blob.WriteFloat(s.Rate); blob.WriteFloat(0); blob.WriteFloat(0);
                        break;
                    case EffectSpawnerKind.Burst:
                        blob.WriteFloat(Math.Max(0, s.Count)); blob.WriteFloat(s.Time); blob.WriteFloat(Math.Max(0f, s.Interval));
                        break;
                    case EffectSpawnerKind.PerDistance:
                        blob.WriteFloat(s.Spacing); blob.WriteFloat(0); blob.WriteFloat(0);
                        break;
                    case EffectSpawnerKind.FromChannel:
                    {
                        int channel = channels.IndexOf(s.Channel);
                        if (channel < 0)
                        {
                            diagnostics.Add(EffectDiagnostic.Error(
                                $"Part '{part.Name}' の FromChannel が読む Channel '{s.Channel}' がありません。", part: part.Id,
                                hint: "Effect の Channels に同じ名前を足してください。"));
                        }
                        blob.WriteFloat(Math.Max(channel, 0)); blob.WriteFloat(Math.Max(1, s.Count)); blob.WriteFloat(0);
                        break;
                    }
                    default:
                        diagnostics.Add(EffectDiagnostic.Error($"Spawn の種類 {s.Kind} は未対応です。", part: part.Id));
                        blob.WriteFloat(0); blob.WriteFloat(0); blob.WriteFloat(0);
                        break;
                }
                for (int w = 4; w < EffectLayoutConstants.SpawnerWords; w++) { blob.WriteUint(0); }
            }
        }

        private static EffectParamPlan? PlanParam(
            EffectModuleParam param, EffectParamValue? value, EffectModuleSource source, EffectModuleInstance instance,
            Guid partId, List<EffectInputPlan> inputs, List<string> channels, BlobWriter blob, uint paramIndex,
            List<EffectDiagnostic> diagnostics)
        {
            EffectParamSource kind = value?.Source ?? EffectParamSource.Constant;
            string where = $"{source.Id}.{param.Name}";

            if (param.Type == EffectValueType.Channel)
            {
                if (kind != EffectParamSource.Constant)
                {
                    diagnostics.Add(EffectDiagnostic.Error($"{where}: Channel 型は Channel 名を結び付けるだけです(乱数範囲・Input は不可)。",
                        file: source.FilePath, line: param.Line, part: partId, module: instance.Id));
                    return null;
                }
                string name = value?.Channel ?? string.Empty;
                uint index = 0xFFFFFFFFu; // 未設定 = emit は何もしない
                if (name.Length > 0)
                {
                    int found = channels.IndexOf(name);
                    if (found < 0)
                    {
                        diagnostics.Add(EffectDiagnostic.Error($"{where}: Channel '{name}' がありません。",
                            file: source.FilePath, line: param.Line, part: partId, module: instance.Id,
                            hint: "Effect の Channels に同じ名前を足してください。"));
                        return null;
                    }
                    index = (uint)found;
                }
                blob.Align(16);
                int channelOffset = blob.Position;
                blob.WriteUint(index);
                blob.Align(16);
                return new EffectParamPlan { Param = param, Source = kind, Offset = channelOffset };
            }

            if (EffectTypes.IsRamp(param.Type))
            {
                if (kind != EffectParamSource.Constant)
                {
                    diagnostics.Add(EffectDiagnostic.Error($"{where}: ランプ型は定数(制御点)だけです。",
                        file: source.FilePath, line: param.Line, part: partId, module: instance.Id));
                    return null;
                }
                blob.Align(16);
                int rampOffset = blob.Position;
                WriteRamp(blob, param.Type, value?.Stops);
                return new EffectParamPlan { Param = param, Source = kind, Offset = rampOffset };
            }

            if (kind == EffectParamSource.Constant || kind == EffectParamSource.RandomRange)
            {
                Vector4 lo = value?.Value ?? param.Default;
                string? problem = EffectTypes.CheckExactInteger(param.Type, lo)
                    ?? (kind == EffectParamSource.RandomRange ? EffectTypes.CheckExactInteger(param.Type, value!.Max) : null);
                if (problem != null)
                {
                    diagnostics.Add(new EffectDiagnostic(EffectDiagnosticSeverity.Error, $"{where}: {problem}",
                        Code: "ZFX0004", File: source.FilePath, Line: param.Line, Part: partId, ModuleInstance: instance.Id,
                        Hint: EffectTypes.ExactIntegerHint));
                    return null;
                }
            }

            switch (kind)
            {
                case EffectParamSource.Constant:
                {
                    int offset = blob.WriteSlot(param.Type, value?.Value ?? param.Default);
                    return new EffectParamPlan { Param = param, Source = kind, Offset = offset };
                }
                case EffectParamSource.RandomRange:
                {
                    if (param.Type == EffectValueType.Bool)
                    {
                        diagnostics.Add(EffectDiagnostic.Error($"{where}: bool に乱数範囲は使えません。",
                            file: source.FilePath, line: param.Line, part: partId, module: instance.Id));
                        return null;
                    }
                    int lo = blob.WriteSlot(param.Type, value!.Value);
                    int hi = blob.WriteSlot(param.Type, value.Max);
                    return new EffectParamPlan
                    {
                        Param = param, Source = kind, Offset = lo, MaxOffset = hi,
                        RandomStream = ParamRandomStreamBase + paramIndex * 4u,
                    };
                }
                case EffectParamSource.Input:
                {
                    EffectInputPlan? input = inputs.FirstOrDefault(i => i.Input.Name == value!.Input);
                    if (input == null)
                    {
                        diagnostics.Add(EffectDiagnostic.Error($"{where}: Input '{value!.Input}' がありません。",
                            file: source.FilePath, line: param.Line, part: partId, module: instance.Id));
                        return null;
                    }
                    if (input.Input.Type != param.Type)
                    {
                        diagnostics.Add(EffectDiagnostic.Error(
                            $"{where}: 型 {EffectTypes.SlangName(param.Type)} に Input '{input.Input.Name}'({EffectTypes.SlangName(input.Input.Type)})は結び付けられません。",
                            file: source.FilePath, line: param.Line, part: partId, module: instance.Id));
                        return null;
                    }
                    // Init は誕生時点の値を直接読む(= 出生時に取り込むのと同じ)。Update / Evaluate は明示の Birth だけ取り込む。
                    bool captured = source.Stage != EffectStage.Init && value!.Capture == EffectInputCapture.Birth;
                    if (captured && !EffectTypes.IsAttributeType(input.Input.Type))
                    {
                        diagnostics.Add(EffectDiagnostic.Error(
                            $"{where}: {EffectTypes.SlangName(input.Input.Type)} の Input は出生時に取り込めません(float〜float4 / uint のみ)。",
                            file: source.FilePath, line: param.Line, part: partId, module: instance.Id));
                        return null;
                    }
                    return new EffectParamPlan { Param = param, Source = kind, Input = input, ReadsCapturedInput = captured };
                }
                default:
                    diagnostics.Add(EffectDiagnostic.Error($"{where}: 値の取り方 {kind} は未対応です。", part: partId, module: instance.Id));
                    return null;
            }
        }

        private static Dictionary<string, EffectAttributeDef> CollectDefinitions(
            EffectModuleLibrary library, List<EffectModulePlan> modules, Guid partId, List<EffectDiagnostic> diagnostics)
        {
            var defs = new Dictionary<string, EffectAttributeDef>(StringComparer.Ordinal);
            foreach (EffectAttributeDef def in EffectStandardAttributes.All)
            {
                defs.Add(def.Name, def);
            }
            // 独自属性はライブラリ全体で 1 つの名前空間(読むだけのモジュールは、書くモジュールが無ければ既定値を読む)。
            IEnumerable<EffectModuleSource> declaring = library.Modules.Concat(modules.Select(m => m.Source)).Distinct();
            foreach (EffectModuleSource source in declaring)
            {
                foreach (EffectDeclaredAttribute declared in source.DeclaredAttributes)
                {
                    if (defs.TryGetValue(declared.Name, out EffectAttributeDef? existing))
                    {
                        if (existing.Type != declared.Type)
                        {
                            bool inPart = modules.Any(m => m.Source == source);
                            string message = $"属性 '{declared.Name}' の型が食い違っています({EffectTypes.SlangName(existing.Type)} と " +
                                             $"{source.Id} の {EffectTypes.SlangName(declared.Type)})。";
                            diagnostics.Add(inPart
                                ? EffectDiagnostic.Error(message, file: source.FilePath, line: declared.Line, part: partId)
                                : EffectDiagnostic.Warning(message, file: source.FilePath, line: declared.Line));
                        }
                        continue;
                    }
                    defs.Add(declared.Name, new EffectAttributeDef(declared.Name, declared.Type, default, DeclaredBy: source.Id));
                }
            }
            return defs;
        }

        private static List<EffectAttributePlan> ClassifyAttributes(
            EffectPart part, List<EffectModulePlan> modules, Dictionary<string, EffectAttributeDef> defs,
            List<EffectInputPlan> inputs, SortedSet<string> capturedInputs, Guid partId, List<EffectDiagnostic> diagnostics)
        {
            var used = new HashSet<string>(StringComparer.Ordinal);
            var writtenBy = new Dictionary<string, HashSet<EffectStage>>(StringComparer.Ordinal);
            foreach (EffectModulePlan m in modules)
            {
                foreach (string name in m.Source.Accessed)
                {
                    if (!defs.TryGetValue(name, out EffectAttributeDef? def))
                    {
                        diagnostics.Add(EffectDiagnostic.Error(
                            $"{m.Source.Id}: 未定義の属性 '{name}'。", file: m.Source.FilePath, part: partId, module: m.Instance.Id,
                            hint: $"標準属性({string.Join(", ", EffectStandardAttributes.All.Select(a => a.Name))})か、" +
                                  $"[ParticleAttribute(\"{name}\", \"float\")] で宣言した名前を使ってください。"));
                        continue;
                    }
                    used.Add(name);
                }
                foreach (string name in m.Source.Writes)
                {
                    if (defs.TryGetValue(name, out EffectAttributeDef? def) && def.FrameworkManaged)
                    {
                        diagnostics.Add(EffectDiagnostic.Error(
                            $"{m.Source.Id}: '{name}' は骨格が管理する属性なので書けません(読むだけ = [Reads])。",
                            file: m.Source.FilePath, part: partId, module: m.Instance.Id));
                        continue;
                    }
                    if (!writtenBy.TryGetValue(name, out HashSet<EffectStage>? stages))
                    {
                        writtenBy[name] = stages = new HashSet<EffectStage>();
                    }
                    stages.Add(m.Stage);
                }
            }

            // Update が読むのに Evaluate しか書かない属性 = 表示値は次フレームへ戻らないので、既定値を読むことになる。
            foreach (EffectModulePlan m in modules.Where(m => m.Stage == EffectStage.Update))
            {
                foreach (string name in m.Source.Reads)
                {
                    if (writtenBy.TryGetValue(name, out HashSet<EffectStage>? stages)
                        && stages.Count == 1 && stages.Contains(EffectStage.Evaluate))
                    {
                        diagnostics.Add(EffectDiagnostic.Warning(
                            $"{m.Source.Id} が読む '{name}' は Evaluate だけが書いています。Evaluate の値は次フレームの Update に戻らないので、既定値を読みます。",
                            file: m.Source.FilePath, part: partId, module: m.Instance.Id));
                    }
                }
            }

            IEnumerable<string> names = EffectStandardAttributes.AlwaysStored
                .Concat(EffectStandardAttributes.RendererAttributes(part))
                .Concat(used);
            var ordered = new List<string>();
            foreach (EffectAttributeDef def in EffectStandardAttributes.All)
            {
                if (names.Contains(def.Name))
                {
                    ordered.Add(def.Name);
                }
            }
            ordered.AddRange(used.Where(n => !EffectStandardAttributes.TryGet(n, out _)).OrderBy(n => n, StringComparer.Ordinal));

            var plans = new List<EffectAttributePlan>();
            foreach (string name in ordered)
            {
                EffectAttributeDef def = defs[name];
                writtenBy.TryGetValue(name, out HashSet<EffectStage>? stages);
                EffectAttributeClass cls;
                if (name == EffectStandardAttributes.Age)
                {
                    cls = EffectAttributeClass.State; // 骨格が毎フレーム進める
                }
                else if (stages != null && stages.Contains(EffectStage.Update))
                {
                    cls = EffectAttributeClass.State;
                }
                else if ((stages != null && stages.Contains(EffectStage.Init)) || def.FrameworkManaged
                         || EffectStandardAttributes.AlwaysStored.Contains(name))
                {
                    cls = EffectAttributeClass.Birth;
                }
                else if (stages != null && stages.Contains(EffectStage.Evaluate))
                {
                    cls = EffectAttributeClass.Display;
                }
                else
                {
                    cls = EffectAttributeClass.Constant;
                }
                plans.Add(new EffectAttributePlan { Def = def, Class = cls });
            }

            foreach (string inputName in capturedInputs)
            {
                EffectInputPlan input = inputs.First(i => i.Input.Name == inputName);
                plans.Add(new EffectAttributePlan
                {
                    Def = new EffectAttributeDef(input.CapturedAttributeName, input.Input.Type, input.Input.Default,
                        Description: $"Input '{inputName}' の出生時の値"),
                    Class = EffectAttributeClass.Birth,
                    IsCapturedInput = true,
                });
            }
            return plans;
        }

        // -----------------------------------------------------------------------------------------

        /// <summary>モジュールインスタンスの salt(Guid の FNV-1a)。</summary>
        public static uint SaltOf(Guid id)
        {
            uint h = 2166136261u;
            foreach (byte b in id.ToByteArray())
            {
                h ^= b;
                h *= 16777619u;
            }
            return h;
        }

        private static void WriteRamp(BlobWriter blob, EffectValueType type, List<EffectRampStop>? stops)
        {
            Vector4 fallback = EffectModuleParser.DefaultFor(type);
            List<EffectRampStop> sorted = (stops ?? new List<EffectRampStop>()).OrderBy(s => s.Time).ToList();
            for (int i = 0; i < EffectTypes.RampSamples; i++)
            {
                float t = i / (float)(EffectTypes.RampSamples - 1);
                Vector4 v = SampleRamp(sorted, t, fallback);
                if (type == EffectValueType.FloatRamp)
                {
                    blob.WriteFloat(v.X);
                }
                else
                {
                    blob.WriteFloat(v.X); blob.WriteFloat(v.Y); blob.WriteFloat(v.Z); blob.WriteFloat(v.W);
                }
            }
        }

        public static Vector4 SampleRamp(IReadOnlyList<EffectRampStop> sorted, float t, Vector4 fallback)
        {
            if (sorted.Count == 0) { return fallback; }
            if (t <= sorted[0].Time) { return sorted[0].Value; }
            for (int i = 1; i < sorted.Count; i++)
            {
                if (t <= sorted[i].Time)
                {
                    EffectRampStop a = sorted[i - 1];
                    EffectRampStop b = sorted[i];
                    float span = b.Time - a.Time;
                    float f = span > 1e-6f ? (t - a.Time) / span : 1f;
                    return a.Value + (b.Value - a.Value) * f;
                }
            }
            return sorted[^1].Value;
        }

        private static int Align16(int value) => (value + 15) & ~15;

        private static int CountErrors(List<EffectDiagnostic> diagnostics) =>
            diagnostics.Count(d => d.Severity == EffectDiagnosticSeverity.Error);

        /// <summary>パラメータ領域の書き手(リトルエンディアン・スロットは 16B 境界)。</summary>
        internal sealed class BlobWriter
        {
            private readonly MemoryStream _stream = new();
            private readonly BinaryWriter _writer;

            public BlobWriter() => _writer = new BinaryWriter(_stream);

            public int Position => (int)_stream.Position;

            public void WriteUint(uint v) => _writer.Write(v);
            public void WriteFloat(float v) => _writer.Write(v);

            public void Align(int alignment)
            {
                while (_stream.Position % alignment != 0)
                {
                    _writer.Write((byte)0);
                }
            }

            /// <summary>値 1 つを 16B スロットへ書き、スロットの先頭を返す。</summary>
            public int WriteSlot(EffectValueType type, Vector4 value)
            {
                Align(16);
                int offset = Position;
                switch (type)
                {
                    case EffectValueType.Int:
                        _writer.Write((int)value.X);
                        break;
                    case EffectValueType.Uint:
                        _writer.Write((uint)Math.Max(0f, value.X));
                        break;
                    case EffectValueType.Bool:
                        _writer.Write(value.X != 0f ? 1u : 0u);
                        break;
                    default:
                        for (int i = 0; i < EffectTypes.ComponentCount(type); i++)
                        {
                            _writer.Write(value[i]);
                        }
                        break;
                }
                Align(16);
                return offset;
            }

            public byte[] ToArray()
            {
                Align(16);
                _writer.Flush();
                return _stream.ToArray();
            }
        }
    }
}
