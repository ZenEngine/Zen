using System;
using System.Collections.Generic;
using System.Linq;
using ZenEditor.Effect.Compile;
using ZenEditor.Effect.Modules;
using ZenEditor.Effect.Text;
using ZenEditor.Mathematics;

namespace ZenEditor.Effect.Editing
{
    /// <summary>1 回の編集(Undo 1 件)。前後は資産全体のスナップショット。</summary>
    public sealed record EffectEdit(string Label, EffectSnapshot Before, EffectSnapshot After);

    /// <summary>
    /// 資産の編集可能な中身の深いコピー(Undo の単位)。Effect は小さい(Part 数個 × 行 十数個)ので全体で十分。
    /// 同一判定は TOML テキストで行う(dump と同じ = 保存される中身の全部を見る)。
    /// </summary>
    public sealed class EffectSnapshot
    {
        private readonly EffectAsset _content;
        private string? _text;

        private EffectSnapshot(EffectAsset content) => _content = content;

        public static EffectSnapshot Take(EffectAsset asset)
        {
            var copy = new EffectAsset();
            CopyContent(asset, copy);
            return new EffectSnapshot(copy);
        }

        public void ApplyTo(EffectAsset asset) => CopyContent(_content, asset);

        public bool SameAs(EffectSnapshot other) => string.Equals(Text, other.Text, StringComparison.Ordinal);

        private string Text => _text ??= EffectToml.Write(_content);

        private static void CopyContent(EffectAsset from, EffectAsset to)
        {
            to.Inputs = from.Inputs.ConvertAll(i => i.Clone());
            to.Parts = from.Parts.ConvertAll(p => p.Clone());
            to.Channels = from.Channels.ConvertAll(c => c.Clone());
            to.References = from.References.ConvertAll(r => r.Clone());
            to.ChannelCapacity = from.ChannelCapacity;
            to.MaxGeneration = from.MaxGeneration;
            to.BoundsMin = from.BoundsMin;
            to.BoundsMax = from.BoundsMax;
        }
    }

    /// <summary>行のパラメータ 1 つの表示用の組(モジュールの宣言 + スタック上の上書き。上書きが無ければ既定値)。</summary>
    public sealed record EffectParamRow(EffectModuleParam Declaration, EffectParamValue? Override)
    {
        public bool IsOverridden => Override != null;
    }

    /// <summary>
    /// Effect エディタのドキュメント(UI 非依存。EffectSystem.md §6)。スタック(Part > Spawn / Behavior / Look)の操作を、
    /// 1 操作 = Undo 1 件として行う。
    /// <list type="bullet">
    ///   <item>編集中の真実は <see cref="Asset"/> そのもの(カーブのような別表現を持たない)。</item>
    ///   <item>Undo: <see cref="Mutate"/> ごと、またはジェスチャ(<see cref="BeginGesture"/> / <see cref="EndGesture"/>。
    ///   スライダのドラッグなど)ごとに全体スナップショットを前後で取り、差分があれば <see cref="EditCommitted"/> を出す。
    ///   ホスト(VM)が IUndoRedo へ積む。</item>
    ///   <item>中身が変わるたびに <see cref="Changed"/>(Undo/Redo の差し戻しも含む)。プレビューと検査はこれで走らせる。</item>
    /// </list>
    /// </summary>
    public sealed class EffectDocument
    {
        private EffectSnapshot? _gestureBefore;
        private bool _restoring;

        public EffectDocument(EffectAsset asset, EffectModuleLibrary library)
        {
            Asset = asset;
            Library = library;
            asset.EnsureShape();
        }

        public EffectAsset Asset { get; }
        public EffectModuleLibrary Library { get; }

        /// <summary>このドキュメントの資産の AssetId(自分自身の参照を見つける。空 = 調べない)。</summary>
        public AssetId AssetId { get; set; }

        /// <summary>参照先 Effect の引き方(保存済みのソースを読む。EffectSystem.md §1-1)。null なら参照はエラーになる。</summary>
        public EffectReferenceResolver? ReferenceResolver { get; set; }

        /// <summary>検査・cook に渡す設定(参照の解決と自分の AssetId を含む)。</summary>
        public EffectCompileOptions CompileOptions(bool compileShaders, System.Threading.CancellationToken cancellationToken = default) => new()
        {
            CompileShaders = compileShaders,
            CancellationToken = cancellationToken,
            ResolveReference = ReferenceResolver,
            SelfId = AssetId,
        };

        /// <summary>1 回の編集が確定した(Undo 1 件)。</summary>
        public event Action<EffectEdit>? EditCommitted;

        /// <summary>中身が変わった(編集の確定・ジェスチャ中の途中値・Undo/Redo の差し戻し)。</summary>
        public event Action? Changed;

        public bool InGesture => _gestureBefore != null;

        // ---- スナップショット / Undo ----

        public EffectSnapshot Snapshot() => EffectSnapshot.Take(Asset);

        public void Restore(EffectSnapshot snapshot)
        {
            _restoring = true;
            try
            {
                snapshot.ApplyTo(Asset);
                Asset.EnsureShape();
            }
            finally
            {
                _restoring = false;
            }
            Changed?.Invoke();
        }

        /// <summary>1 回の編集として行う(前後スナップショットで Undo 可能。差分なしは積まない)。ジェスチャ中はジェスチャにまとまる。</summary>
        public void Mutate(string label, Action action)
        {
            if (_gestureBefore != null)
            {
                action();
                Changed?.Invoke();
                return;
            }
            EffectSnapshot before = Snapshot();
            action();
            Commit(label, before);
        }

        /// <summary>連続した変更(ドラッグなど)を 1 件にまとめ始める。途中の <see cref="Mutate"/> は Undo に積まず <see cref="Changed"/> だけ出す。</summary>
        public void BeginGesture()
        {
            if (_restoring)
            {
                return;
            }
            _gestureBefore ??= Snapshot();
        }

        /// <summary>ジェスチャを閉じる。<paramref name="cancel"/> なら開始時へ戻す(Undo に積まない)。</summary>
        public void EndGesture(string label, bool cancel = false)
        {
            EffectSnapshot? before = _gestureBefore;
            _gestureBefore = null;
            if (before == null)
            {
                return;
            }
            if (cancel)
            {
                Restore(before);
                return;
            }
            Commit(label, before);
        }

        private void Commit(string label, EffectSnapshot before)
        {
            EffectSnapshot after = Snapshot();
            if (after.SameAs(before))
            {
                return;
            }
            Changed?.Invoke();
            EditCommitted?.Invoke(new EffectEdit(label, before, after));
        }

        // ---- 検索 ----

        public EffectPart? FindPart(Guid id) => Asset.Parts.FirstOrDefault(p => p.Id == id);

        public EffectPart PartOf(Guid id) => FindPart(id) ?? throw new ArgumentException($"Part {id} がありません。", nameof(id));

        public EffectModuleInstance? FindModule(Guid partId, Guid instanceId) =>
            FindPart(partId)?.Behavior.FirstOrDefault(m => m.Id == instanceId);

        public EffectModuleSource? SourceOf(EffectModuleInstance instance) =>
            Library.TryGet(instance.Module, out EffectModuleSource source) ? source : null;

        /// <summary>行の段階(モジュールが見つからなければ null = スタックでは「不明」の欄に出す)。</summary>
        public EffectStage? StageOf(EffectModuleInstance instance) => SourceOf(instance)?.Stage;

        /// <summary>Part の行を段階ごとに(スタック UI の 3 欄 = 生まれたとき / 毎フレーム / 表示)。順序は保存順。</summary>
        public IReadOnlyList<EffectModuleInstance> ModulesIn(EffectPart part, EffectStage? stage) =>
            part.Behavior.Where(m => StageOf(m) == stage).ToList();

        /// <summary>行のパラメータ(モジュールの宣言順)。宣言に無い上書き(モジュールの改名などで浮いたもの)は含めない。</summary>
        public IReadOnlyList<EffectParamRow> ParamsOf(EffectModuleInstance instance)
        {
            EffectModuleSource? source = SourceOf(instance);
            if (source == null)
            {
                return Array.Empty<EffectParamRow>();
            }
            return source.Params.Select(p => new EffectParamRow(p, instance.Params.FirstOrDefault(v => v.Name == p.Name))).ToList();
        }

        /// <summary>メニューに出すモジュール(段階ごと、Menu のパス順)。</summary>
        public IReadOnlyList<EffectModuleSource> AvailableModules(EffectStage stage) =>
            Library.Modules.Where(m => m.Stage == stage).OrderBy(m => m.Menu, StringComparer.Ordinal).ToList();

        // ---- Part ----

        public EffectPart AddPart(string name)
        {
            var part = new EffectPart { Name = UniquePartName(name) };
            part.Spawn.Add(new EffectSpawner { Kind = EffectSpawnerKind.Rate, Rate = 10f });
            Mutate("Add part", () => Asset.Parts.Add(part));
            return part;
        }

        /// <summary>Part を複製する(id はすべて振り直す = 乱数の salt も変わる)。</summary>
        public EffectPart DuplicatePart(Guid id)
        {
            EffectPart source = PartOf(id);
            EffectPart copy = source.Clone();
            copy.Id = Guid.NewGuid();
            copy.Name = UniquePartName(source.Name);
            copy.Spawn.ForEach(s => s.Id = Guid.NewGuid());
            copy.Behavior.ForEach(m => m.Id = Guid.NewGuid());
            copy.Renderers.ForEach(r => r.Id = Guid.NewGuid());
            Mutate("Duplicate part", () => Asset.Parts.Insert(Asset.Parts.IndexOf(source) + 1, copy));
            return copy;
        }

        public void RemovePart(Guid id)
        {
            EffectPart part = PartOf(id);
            Mutate("Remove part", () => Asset.Parts.Remove(part));
        }

        public void MovePart(Guid id, int newIndex)
        {
            EffectPart part = PartOf(id);
            Mutate("Move part", () => MoveWithin(Asset.Parts, part, newIndex));
        }

        public void RenamePart(Guid id, string name)
        {
            EffectPart part = PartOf(id);
            string trimmed = name.Trim();
            if (trimmed.Length == 0)
            {
                return;
            }
            Mutate("Rename part", () => part.Name = trimmed);
        }

        public void SetPartEnabled(Guid id, bool enabled)
        {
            EffectPart part = PartOf(id);
            Mutate(enabled ? "Enable part" : "Disable part", () => part.Enabled = enabled);
        }

        public void SetPartCapacity(Guid id, int capacity)
        {
            EffectPart part = PartOf(id);
            Mutate("Set capacity", () => part.Capacity = Math.Clamp(capacity, 1, EffectPart.MaxCapacity));
        }

        // ---- Renderers(Look 欄。1 つ以上・並び = 描画順)----

        public EffectRenderer? FindRenderer(Guid partId, Guid rendererId) =>
            FindPart(partId)?.Renderers.FirstOrDefault(r => r.Id == rendererId);

        public EffectRenderer AddRenderer(Guid partId, EffectRendererKind kind)
        {
            EffectPart part = PartOf(partId);
            var renderer = new EffectRenderer { Kind = kind };
            Mutate("Add renderer", () => part.Renderers.Add(renderer));
            return renderer;
        }

        /// <summary>最後の 1 つは消せない(描かないなら無効にする)= 何もしない。</summary>
        public void RemoveRenderer(Guid partId, Guid rendererId)
        {
            EffectPart part = PartOf(partId);
            if (part.Renderers.Count <= 1 || part.Renderers.All(r => r.Id != rendererId))
            {
                return;
            }
            Mutate("Remove renderer", () => part.Renderers.RemoveAll(r => r.Id == rendererId));
        }

        public void EditRenderer(Guid partId, Guid rendererId, Action<EffectRenderer> edit)
        {
            EffectRenderer renderer = PartOf(partId).Renderers.FirstOrDefault(r => r.Id == rendererId)
                ?? throw new ArgumentException($"renderer {rendererId} がありません。", nameof(rendererId));
            Mutate("Edit renderer", () => edit(renderer));
        }

        /// <summary>1 つ上 / 下へ(<paramref name="delta"/> = -1 / +1 = 描画順が変わる)。端なら何もしない。</summary>
        public void MoveRenderer(Guid partId, Guid rendererId, int delta)
        {
            EffectPart part = PartOf(partId);
            EffectRenderer renderer = part.Renderers.First(r => r.Id == rendererId);
            int target = part.Renderers.IndexOf(renderer) + delta;
            if (target < 0 || target >= part.Renderers.Count)
            {
                return;
            }
            Mutate("Move renderer", () => MoveWithin(part.Renderers, renderer, target));
        }

        private string UniquePartName(string name)
        {
            string baseName = string.IsNullOrWhiteSpace(name) ? "Part" : name.Trim();
            if (Asset.Parts.All(p => p.Name != baseName))
            {
                return baseName;
            }
            for (int i = 2; ; i++)
            {
                string candidate = $"{baseName} {i}";
                if (Asset.Parts.All(p => p.Name != candidate))
                {
                    return candidate;
                }
            }
        }

        // ---- Spawn ----

        public EffectSpawner AddSpawner(Guid partId, EffectSpawnerKind kind)
        {
            EffectPart part = PartOf(partId);
            var spawner = new EffectSpawner { Kind = kind };
            if (kind == EffectSpawnerKind.FromChannel && Asset.Channels.Count > 0)
            {
                spawner.Channel = Asset.Channels[0].Name;
            }
            Mutate("Add spawner", () => part.Spawn.Add(spawner));
            return spawner;
        }

        public void RemoveSpawner(Guid partId, Guid spawnerId)
        {
            EffectPart part = PartOf(partId);
            Mutate("Remove spawner", () => part.Spawn.RemoveAll(s => s.Id == spawnerId));
        }

        public void EditSpawner(Guid partId, Guid spawnerId, Action<EffectSpawner> edit)
        {
            EffectSpawner spawner = PartOf(partId).Spawn.FirstOrDefault(s => s.Id == spawnerId)
                ?? throw new ArgumentException($"spawner {spawnerId} がありません。", nameof(spawnerId));
            Mutate("Edit spawner", () => edit(spawner));
        }

        // ---- Behavior(行)----

        /// <summary>
        /// モジュールを足す。<paramref name="index"/> を省くと同じ段階の欄の末尾(= 保存順でその段階の最後の行の直後。
        /// 段階の違う行どうしの順序は実行に関係しないが、保存順を欄の見た目と揃えておく)。
        /// </summary>
        public EffectModuleInstance AddModule(Guid partId, string moduleId, int? index = null)
        {
            EffectPart part = PartOf(partId);
            if (!Library.TryGet(moduleId, out EffectModuleSource source))
            {
                throw new ArgumentException($"モジュール '{moduleId}' がありません。", nameof(moduleId));
            }
            var instance = new EffectModuleInstance { Module = moduleId };
            Mutate($"Add {source.Menu}", () =>
            {
                int at = index ?? InsertionIndexFor(part, source.Stage);
                part.Behavior.Insert(Math.Clamp(at, 0, part.Behavior.Count), instance);
            });
            return instance;
        }

        private int InsertionIndexFor(EffectPart part, EffectStage stage)
        {
            int last = -1;
            for (int i = 0; i < part.Behavior.Count; i++)
            {
                EffectStage? s = StageOf(part.Behavior[i]);
                if (s.HasValue && s.Value <= stage)
                {
                    last = i;
                }
            }
            return last + 1;
        }

        public void RemoveModule(Guid partId, Guid instanceId)
        {
            EffectPart part = PartOf(partId);
            Mutate("Remove module", () => part.Behavior.RemoveAll(m => m.Id == instanceId));
        }

        /// <summary>行を保存順の <paramref name="newIndex"/> へ動かす(同じ段階の中の順序 = 実行順)。</summary>
        public void MoveModule(Guid partId, Guid instanceId, int newIndex)
        {
            EffectPart part = PartOf(partId);
            EffectModuleInstance instance = part.Behavior.FirstOrDefault(m => m.Id == instanceId)
                ?? throw new ArgumentException($"行 {instanceId} がありません。", nameof(instanceId));
            Mutate("Move module", () => MoveWithin(part.Behavior, instance, newIndex));
        }

        /// <summary>同じ段階の欄の中で 1 つ上 / 下へ(<paramref name="delta"/> = -1 / +1)。欄の端なら何もしない。</summary>
        public void MoveModuleWithinStage(Guid partId, Guid instanceId, int delta)
        {
            EffectPart part = PartOf(partId);
            EffectModuleInstance instance = part.Behavior.First(m => m.Id == instanceId);
            List<EffectModuleInstance> lane = ModulesIn(part, StageOf(instance)).ToList();
            int at = lane.IndexOf(instance);
            int target = at + delta;
            if (target < 0 || target >= lane.Count)
            {
                return;
            }
            int newIndex = part.Behavior.IndexOf(lane[target]);
            Mutate("Move module", () => MoveWithin(part.Behavior, instance, newIndex));
        }

        public void SetModuleEnabled(Guid partId, Guid instanceId, bool enabled)
        {
            EffectModuleInstance instance = FindModule(partId, instanceId)
                ?? throw new ArgumentException($"行 {instanceId} がありません。", nameof(instanceId));
            Mutate(enabled ? "Enable module" : "Disable module", () => instance.Enabled = enabled);
        }

        /// <summary>パラメータの上書きを編集する(無ければモジュールの既定値から作る)。</summary>
        public void EditParam(Guid partId, Guid instanceId, string name, Action<EffectParamValue> edit)
        {
            EffectModuleInstance instance = FindModule(partId, instanceId)
                ?? throw new ArgumentException($"行 {instanceId} がありません。", nameof(instanceId));
            Mutate($"Edit {name}", () =>
            {
                EffectParamValue value = instance.Params.FirstOrDefault(p => p.Name == name) ?? CreateOverride(instance, name);
                edit(value);
            });
        }

        /// <summary>上書きを外してモジュールの既定値へ戻す。</summary>
        public void ResetParam(Guid partId, Guid instanceId, string name)
        {
            EffectModuleInstance instance = FindModule(partId, instanceId)
                ?? throw new ArgumentException($"行 {instanceId} がありません。", nameof(instanceId));
            Mutate($"Reset {name}", () => instance.Params.RemoveAll(p => p.Name == name));
        }

        private EffectParamValue CreateOverride(EffectModuleInstance instance, string name)
        {
            EffectModuleParam? declaration = SourceOf(instance)?.FindParam(name);
            Vector4 value = declaration?.Default ?? default;
            var created = new EffectParamValue { Name = name, Value = value, Max = value };
            instance.Params.Add(created);
            return created;
        }

        // ---- 参照(EffectSystem.md §1-1)----

        public EffectReference? FindReference(Guid id) => Asset.References.FirstOrDefault(r => r.Id == id);

        public EffectReference ReferenceOf(Guid id) =>
            FindReference(id) ?? throw new ArgumentException($"参照 {id} がありません。", nameof(id));

        /// <summary>別 Effect の参照を足す(同じ Effect を何度でも。名前は重ならないように番号を付ける)。</summary>
        public EffectReference AddReference(AssetId effect, string name)
        {
            var reference = new EffectReference
            {
                Effect = effect,
                Name = UniqueName(string.IsNullOrWhiteSpace(name) ? "Reference" : name, Asset.References.Select(r => r.Name)),
            };
            Mutate("Add reference", () => Asset.References.Add(reference));
            return reference;
        }

        public void RemoveReference(Guid id)
        {
            EffectReference reference = ReferenceOf(id);
            Mutate("Remove reference", () => Asset.References.Remove(reference));
        }

        /// <summary>参照を編集する(配置・参照先・名前・有効)。ジェスチャ中はまとまる。</summary>
        public void EditReference(Guid id, Action<EffectReference> edit)
        {
            EffectReference reference = ReferenceOf(id);
            Mutate("Edit reference", () => edit(reference));
        }

        /// <summary>参照先の Input の結び付けを編集する(無ければ作る)。</summary>
        public void EditReferenceInput(Guid id, string input, Action<EffectReferenceInput> edit)
        {
            EffectReference reference = ReferenceOf(id);
            Mutate($"Edit {input}", () =>
            {
                EffectReferenceInput binding = reference.Inputs.FirstOrDefault(i => i.Name == input) ?? AddBinding(reference, input);
                edit(binding);
            });
        }

        /// <summary>結び付けを外して参照先の既定値へ戻す。</summary>
        public void ResetReferenceInput(Guid id, string input)
        {
            EffectReference reference = ReferenceOf(id);
            Mutate($"Reset {input}", () => reference.Inputs.RemoveAll(i => i.Name == input));
        }

        private static EffectReferenceInput AddBinding(EffectReference reference, string input)
        {
            var created = new EffectReferenceInput { Name = input };
            reference.Inputs.Add(created);
            return created;
        }

        /// <summary>参照先(保存済みのソース)。読めなければ null。</summary>
        public EffectReferenceTarget? ResolveReference(EffectReference reference) =>
            reference.Effect.IsValid ? ReferenceResolver?.Invoke(reference.Effect) : null;

        /// <summary>
        /// 「切り離して編集」: 参照先の Part をこの Effect へコピーして参照を外す(Undo 1 件)。Part・行・spawner の id は振り直す
        /// (= 乱数は変わる)。参照先の Input を読むパラメータは、結び付けが親の Input ならその Input へ付け替え、
        /// 定数(または結び付け無し = 参照先の既定値)なら定数にする。参照先の Channel は参照名を前に付けてこの Effect へ足す。
        /// 配置は Part へ持ち込めないので、位置・回転・スケールが単位でなければ false(理由は <paramref name="reason"/>)。
        /// </summary>
        public bool DetachReference(Guid id, out string? reason)
        {
            EffectReference reference = ReferenceOf(id);
            reason = null;
            EffectReferenceTarget? target = ResolveReference(reference);
            if (target == null)
            {
                reason = "参照先の Effect を読めません。";
                return false;
            }
            if (reference.Position != default || reference.Rotation != default || reference.Scale != 1f)
            {
                reason = "配置(位置・回転・スケール)がある参照は切り離せません(Part は配置を持たない)。配置を 0 / 1 に戻してから切り離してください。";
                return false;
            }
            EffectAsset child = target.Asset;
            child.EnsureShape();
            if (child.References.Count > 0)
            {
                reason = "参照先がさらに参照を持っています。";
                return false;
            }

            string prefix = reference.Name;
            var channelNames = new Dictionary<string, string>(StringComparer.Ordinal);
            foreach (EffectChannelDef channel in child.Channels)
            {
                channelNames[channel.Name] = UniqueName(Sanitize(prefix) + channel.Name,
                    Asset.Channels.Select(c => c.Name).Concat(channelNames.Values));
            }
            var parts = new List<EffectPart>();
            foreach (EffectPart source in child.Parts)
            {
                EffectPart copy = source.Clone();
                copy.Id = Guid.NewGuid();
                copy.Name = $"{prefix} {source.Name}";
                foreach (EffectSpawner spawner in copy.Spawn)
                {
                    spawner.Id = Guid.NewGuid();
                    if (channelNames.TryGetValue(spawner.Channel, out string? renamed))
                    {
                        spawner.Channel = renamed;
                    }
                }
                foreach (EffectModuleInstance module in copy.Behavior)
                {
                    module.Id = Guid.NewGuid();
                    foreach (EffectParamValue value in module.Params)
                    {
                        if (channelNames.TryGetValue(value.Channel, out string? renamed))
                        {
                            value.Channel = renamed;
                        }
                        if (value.Source == EffectParamSource.Input)
                        {
                            ResolveDetachedInput(value, reference, child);
                        }
                    }
                }
                parts.Add(copy);
            }
            Mutate("Detach reference", () =>
            {
                Asset.References.Remove(reference);
                Asset.Parts.AddRange(parts);
                foreach (string name in channelNames.Values)
                {
                    Asset.Channels.Add(new EffectChannelDef { Name = name });
                }
            });
            return true;
        }

        /// <summary>切り離した Part のパラメータが参照先の Input を読んでいたら、結び付けの先へ付け替える。</summary>
        private static void ResolveDetachedInput(EffectParamValue value, EffectReference reference, EffectAsset child)
        {
            EffectReferenceInput? binding = reference.Inputs.FirstOrDefault(i => i.Name == value.Input);
            if (binding is { Source: EffectReferenceInputSource.Input })
            {
                value.Input = binding.Input; // 親の Input を読む(取り込み方はそのまま)
                return;
            }
            Vector4 constant = binding?.Value ?? child.Inputs.FirstOrDefault(i => i.Name == value.Input)?.Default ?? default;
            value.Source = EffectParamSource.Constant;
            value.Value = constant;
            value.Max = constant;
            value.Input = string.Empty;
            value.Capture = EffectInputCapture.Default;
        }

        private static string Sanitize(string name)
        {
            string text = new(name.Where(char.IsLetterOrDigit).ToArray());
            return text.Length > 0 && char.IsLetter(text[0]) ? text : "Ref" + text;
        }

        // ---- Inputs / Channels / 全体 ----

        public EffectInput AddInput(string name, EffectValueType type)
        {
            var input = new EffectInput { Name = UniqueName(name, Asset.Inputs.Select(i => i.Name)), Type = type };
            Mutate("Add input", () => Asset.Inputs.Add(input));
            return input;
        }

        public void RemoveInput(string name) => Mutate("Remove input", () => Asset.Inputs.RemoveAll(i => i.Name == name));

        public void EditInput(string name, Action<EffectInput> edit)
        {
            EffectInput input = Asset.Inputs.FirstOrDefault(i => i.Name == name)
                ?? throw new ArgumentException($"Input '{name}' がありません。", nameof(name));
            Mutate("Edit input", () => edit(input));
        }

        public EffectChannelDef AddChannel(string name)
        {
            var channel = new EffectChannelDef { Name = UniqueName(name, Asset.Channels.Select(c => c.Name)) };
            Mutate("Add channel", () => Asset.Channels.Add(channel));
            return channel;
        }

        public void RemoveChannel(string name) => Mutate("Remove channel", () => Asset.Channels.RemoveAll(c => c.Name == name));

        public void SetBounds(Vector3 min, Vector3 max) => Mutate("Set bounds", () =>
        {
            Asset.BoundsMin = min;
            Asset.BoundsMax = max;
        });

        /// <summary>TOML の中身で置き換える(effect.apply と同じ。AI の書いたテキストをエディタで取り込む口)。Undo 1 件。</summary>
        public bool ApplyText(string text, List<EffectDiagnostic> diagnostics)
        {
            EffectAsset? parsed = EffectToml.Read(text, diagnostics);
            if (parsed == null)
            {
                return false;
            }
            Mutate("Apply text", () => EffectToml.CopyInto(parsed, Asset));
            return true;
        }

        public string ToText() => EffectToml.Write(Asset, Library);

        // ---- 検査 ----

        /// <summary>シェーダを通さない検査(モジュール解決・属性分類・レイアウト・コード生成)。編集ごとに回せる軽さ。</summary>
        public IReadOnlyList<EffectDiagnostic> Analyze(string name) => AnalyzeResult(name).Diagnostics;

        /// <summary><see cref="Analyze"/> の結果全体(Part ごとの配置・メモリも見る呼び出し側向け)。</summary>
        public EffectCompileResult AnalyzeResult(string name) =>
            new EffectCompiler(Library).Compile(Asset, name, CompileOptions(compileShaders: false));

        private static string UniqueName(string name, IEnumerable<string> existing)
        {
            var taken = new HashSet<string>(existing, StringComparer.Ordinal);
            string baseName = string.IsNullOrWhiteSpace(name) ? "Value" : name.Trim();
            if (!taken.Contains(baseName))
            {
                return baseName;
            }
            for (int i = 2; ; i++)
            {
                if (!taken.Contains(baseName + i))
                {
                    return baseName + i;
                }
            }
        }

        private static void MoveWithin<T>(List<T> list, T item, int newIndex)
        {
            int at = list.IndexOf(item);
            if (at < 0)
            {
                return;
            }
            list.RemoveAt(at);
            list.Insert(Math.Clamp(newIndex, 0, list.Count), item);
        }
    }
}
