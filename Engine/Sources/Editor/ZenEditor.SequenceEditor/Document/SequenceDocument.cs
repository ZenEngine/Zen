using ZenEditor.UndoRedo;
using System;
using System.Collections.Generic;
using System.Linq;
using ZenEditor.Controls.Curves;
using ZenEditor.Controls.Timeline;
using ZenEditor.Controls.Tracks;
using ZenEditor.Reflection;
using ZenEditor.Sequence;

namespace ZenEditor.SequenceEditor.Document
{
    /// <summary>行の意味(TrackRow.Tag)。行 → 編集表現の対応はここだけが知る。</summary>
    public abstract class SequenceRowTag
    {
        public SequenceBinding? Binding { get; init; }
    }

    public sealed class BindingRowTag : SequenceRowTag { }

    public sealed class CameraCutsRowTag : SequenceRowTag { }

    /// <summary>カーブ束を持つ行(Transform / Property)。<see cref="Curves"/> が編集の真実で、保存時に Asset へ写す。</summary>
    public sealed class CurveRowTag : SequenceRowTag
    {
        public required FloatCurve[] Curves { get; init; }
        public required string[] ChannelNames { get; init; }
        public SequenceTransformTrack? Transform { get; init; }
        public SequencePropertyTrack? Property { get; init; }
        /// <summary>トラックのチャンネル列の中でこの行が受け持つ先頭位置(Transform の Location/Rotation/Scale 分割用)。</summary>
        public int ChannelOffset { get; init; }
    }

    /// <summary>カーブ行をまとめる親行(Transform)。子行のカーブ全部をカーブエディタへ載せる。</summary>
    public sealed class CurveGroupRowTag : SequenceRowTag
    {
        public required SequenceTransformTrack Transform { get; init; }
        public required FloatCurve[] Curves { get; init; }
        public required string[] ChannelNames { get; init; }
    }

    public sealed class AnimClipRowTag : SequenceRowTag
    {
        public required SequenceAnimClipTrack Track { get; init; }
    }

    public sealed class EventsRowTag : SequenceRowTag
    {
        public required SequenceEventTrack Track { get; init; }
    }

    public sealed class VisibilityRowTag : SequenceRowTag
    {
        public required SequenceVisibilityTrack Track { get; init; }
    }

    /// <summary>1 回の編集の前後(Undo の材料)。</summary>
    public sealed class SequenceEdit
    {
        public SequenceEdit(string label, SequenceSnapshot before, SequenceSnapshot after)
        {
            Label = label;
            Before = before;
            After = after;
        }

        public string Label { get; }
        public SequenceSnapshot Before { get; }
        public SequenceSnapshot After { get; }
    }

    /// <summary>
    /// シーケンスの編集セッション(UI 非依存)。<see cref="SequenceAsset"/>(編集表現)を Controls の
    /// Timeline/Tracks/Curves の状態へ写し、編集を Asset へ書き戻す(<see cref="Capture"/>)。
    /// <list type="bullet">
    ///   <item>行ツリー: Camera Cuts(区間・重なり禁止)/ バインディングごとに親行(まとめキー)+ Transform(9 カーブ)
    ///   / Property(1〜4 カーブ)/ Animation(区間)/ Events(キー)/ Visibility(区間)。シーケンス全体の Events は最上位。</item>
    ///   <item>カーブの編集の真実は <see cref="FloatCurve"/>(ドープシートとカーブエディタが同じモデルを触る)。
    ///   区間/イベントの真実はチャンネル。Asset のリストは <see cref="Capture"/> で写す(保存・cook・スナップショットの直前)。</item>
    ///   <item>Undo: 1 ジェスチャ(EditStarted/EditEnded)または構造操作(<see cref="Mutate"/>)ごとに全体スナップショットを
    ///   前後で取り <see cref="EditCommitted"/> を出す。ホスト(VM)が IUndoRedo へ積む。シーケンスは小さいので全体で十分。</item>
    /// </list>
    /// </summary>
    public sealed class SequenceDocument : IChannelValueSource
    {
        private readonly Dictionary<Guid, bool> _expanded = new();
        private SequenceSnapshot? _gestureBefore;
        private bool _rebuilding;

        public SequenceDocument(SequenceAsset asset)
        {
            Asset = asset;
            Time = new TimeViewport { DisplayMode = TimeDisplayMode.Frames };
            Tracks = new TrackAreaState(Time) { RowHeight = 22 };
            Curves = new CurveEditorState(Time);
            Tracks.EditStarted += OnEditStarted;
            Tracks.EditEnded += c => OnEditEnded(c, "Edit tracks");
            Curves.EditStarted += OnEditStarted;
            Curves.EditEnded += c => OnEditEnded(c, "Edit curve");
            Tracks.RowSelectionChanged += OnRowSelectionChanged;
            Rebuild();
            Time.FrameContent(0.05);
        }

        public SequenceAsset Asset { get; }
        public TimeViewport Time { get; }
        public TrackAreaState Tracks { get; }
        /// <summary>フォーカス行のカーブ束(カーブエディタ用)。カーブを持たない行では空。</summary>
        public CurveEditorState Curves { get; }
        public TimeRate Rate => new(Asset.RateNumerator == 0 ? 30u : Asset.RateNumerator, Asset.RateDenominator == 0 ? 1u : Asset.RateDenominator);

        /// <summary>編集が確定した(Undo へ積む・dirty にする)。</summary>
        public event Action<SequenceEdit>? EditCommitted;
        /// <summary>行ツリーを組み直した(選択や表示の付け直し用)。</summary>
        public event Action? Rebuilt;

        // ---- 行ツリー構築 ----

        /// <summary>Asset から行ツリーとチャンネルを組み直す(展開状態はバインディング Id で引き継ぐ)。</summary>
        public void Rebuild()
        {
            _rebuilding = true;
            try
            {
                Time.Rate = Rate;
                (long ps, long pe) = Asset.EffectivePlaybackRange;
                Time.SetContentRange(ps, pe);
                Tracks.Rows.Clear();
                Curves.ClearTracks();
                ResolveProperties();

                var cuts = new SectionChannel(allowOverlap: false);
                cuts.Load(Asset.CameraCuts.OrderBy(c => c.Start).Select(c =>
                    (c.Start, c.End, (string?)BindingName(c.Binding), (object?)c.Binding)));
                Tracks.Rows.Add(new TrackRow("Camera Cuts", sections: cuts, colorIndex: 4) { Tag = new CameraCutsRowTag() });

                foreach (SequenceEventTrack t in Asset.EventTracks.Where(t => t.Binding == Guid.Empty))
                {
                    Tracks.Rows.Add(MakeEventsRow(t, null));
                }

                foreach (SequenceBinding b in Asset.Bindings)
                {
                    var row = new TrackRow(string.IsNullOrEmpty(b.Name) ? "(unnamed)" : b.Name) { Tag = new BindingRowTag { Binding = b } };
                    row.IsExpanded = !_expanded.TryGetValue(b.Id, out bool expanded) || expanded;
                    ApplyBindingStatus(row, b);
                    foreach (SequenceTransformTrack t in Asset.TransformTracks.Where(t => t.Binding == b.Id))
                    {
                        t.EnsureChannels();
                        // Transform = 親行(まとめキー)+ Location / Rotation / Scale の子行(各 3 チャンネル)。
                        var all = new List<FloatCurve>();
                        var group = new TrackRow("Transform");
                        string[] xyz = { "X", "Y", "Z" };
                        for (int part = 0; part < 3; part++)
                        {
                            string name = part switch { 0 => "Location", 1 => "Rotation", _ => "Scale" };
                            TrackRow sub = MakeCurveRow(name, 0, b, t.Channels.GetRange(part * 3, 3), xyz, false,
                                new CurveRowTag { Binding = b, Transform = t, Curves = Array.Empty<FloatCurve>(), ChannelNames = xyz, ChannelOffset = part * 3 });
                            all.AddRange(((CurveRowTag)sub.Tag!).Curves);
                            group.Children.Add(sub);
                        }
                        group.Tag = new CurveGroupRowTag { Binding = b, Transform = t, Curves = all.ToArray(), ChannelNames = SequenceTransformTrack.ChannelNames };
                        group.IsExpanded = !_expanded.TryGetValue(TransformKey(b.Id), out bool tx) || tx;
                        row.Children.Add(group);
                    }
                    foreach (SequencePropertyTrack t in Asset.PropertyTracks.Where(t => t.Binding == b.Id))
                    {
                        t.EnsureChannels();
                        string[] names = Enumerable.Range(0, t.Channels.Count).Select(i => SequencePropertyTrack.ChannelName(t.Kind, i)).ToArray();
                        TrackRow propRow = MakeCurveRow(t.Path, 3, b, t.Channels, names, SequencePropertyTrack.IsStepOnly(t.Kind),
                            new CurveRowTag { Binding = b, Property = t, Curves = Array.Empty<FloatCurve>(), ChannelNames = names });
                        if (_resolutions.TryGetValue(t, out SequencePropertyResolution res))
                        {
                            (TrackRowStatus status, string? text) = StatusOf(res);
                            propRow.Status = status;
                            propRow.StatusText = text;
                        }
                        row.Children.Add(propRow);
                    }
                    foreach (SequenceAnimClipTrack t in Asset.AnimClipTracks.Where(t => t.Binding == b.Id))
                    {
                        var ch = new SectionChannel(allowOverlap: false);
                        ch.Load(t.Sections.OrderBy(s => s.Start).Select(s => (s.Start, s.End, (string?)ClipLabel(s), (object?)s)));
                        row.Children.Add(new TrackRow("Animation", sections: ch, colorIndex: 2) { Tag = new AnimClipRowTag { Binding = b, Track = t } });
                    }
                    foreach (SequenceEventTrack t in Asset.EventTracks.Where(t => t.Binding == b.Id))
                    {
                        row.Children.Add(MakeEventsRow(t, b));
                    }
                    foreach (SequenceVisibilityTrack t in Asset.VisibilityTracks.Where(t => t.Binding == b.Id))
                    {
                        var ch = new SectionChannel(allowOverlap: false);
                        ch.Load(t.Sections.OrderBy(s => s.Start).Select(s => (s.Start, s.End, (string?)"Visible", (object?)null)));
                        row.Children.Add(new TrackRow("Visibility", sections: ch, colorIndex: 1) { Tag = new VisibilityRowTag { Binding = b, Track = t } });
                    }
                    Tracks.Rows.Add(row);
                }
            }
            finally
            {
                _rebuilding = false;
            }
            Rebuilt?.Invoke();
        }

        private TrackRow MakeEventsRow(SequenceEventTrack t, SequenceBinding? binding)
        {
            var ch = new EventKeyChannel();
            ch.Load(t.Keys.OrderBy(k => k.Tick).Select(k => (k.Tick, (string?)k.Name)));
            return new TrackRow("Events", keys: ch, colorIndex: 0) { Tag = new EventsRowTag { Binding = binding, Track = t } };
        }

        private TrackRow MakeCurveRow(string name, int colorIndex, SequenceBinding b, List<SequenceCurve> channels, string[] channelNames, bool stepOnly, CurveRowTag template)
        {
            var curves = new FloatCurve[channels.Count];
            for (int i = 0; i < channels.Count; i++)
            {
                curves[i] = new FloatCurve(Rate, stepOnly);
                curves[i].Load(ToCurveKeys(channels[i]), (CurveExtrapolation)channels[i].PreExtrapolation, (CurveExtrapolation)channels[i].PostExtrapolation);
            }
            var tag = new CurveRowTag { Binding = b, Transform = template.Transform, Property = template.Property, Curves = curves, ChannelNames = channelNames, ChannelOffset = template.ChannelOffset };
            return new TrackRow(name, keys: new CurveKeyChannel(curves), colorIndex: colorIndex) { Tag = tag };
        }

        private static IEnumerable<CurveKey> ToCurveKeys(SequenceCurve curve)
        {
            uint id = 1;
            foreach (SequenceKey k in curve.Keys.OrderBy(k => k.Tick))
            {
                yield return new CurveKey(id++, k.Tick, k.Value, (CurveInterpolation)k.Interpolation, (TangentMode)k.TangentMode, k.InSlope, k.OutSlope);
            }
        }

        private string BindingName(Guid id) => Asset.FindBinding(id)?.Name ?? "(no camera)";

        private static string ClipLabel(SequenceAnimClipSection s) => s.Clip.IsValid ? $"Clip {s.Clip.Low:x8}" : "(no clip)";

        // ---- 書き戻し ----

        /// <summary>チャンネル/カーブの内容を Asset のリストへ写す(保存・cook・スナップショットの直前に呼ぶ)。</summary>
        public void Capture()
        {
            foreach (TrackRow row in Tracks.AllRows())
            {
                switch (row.Tag)
                {
                    case CameraCutsRowTag:
                        Asset.CameraCuts = row.Sections!.Sections.Select(s => new SequenceCameraCut
                        {
                            Start = s.Start,
                            End = s.End,
                            Binding = s.Payload is Guid g ? g : Asset.Bindings.FirstOrDefault()?.Id ?? Guid.Empty,
                        }).ToList();
                        break;
                    case CurveRowTag c:
                        List<SequenceCurve> target = c.Transform?.Channels ?? c.Property!.Channels;
                        for (int i = 0; i < c.Curves.Length && c.ChannelOffset + i < target.Count; i++)
                        {
                            target[c.ChannelOffset + i] = FromFloatCurve(c.Curves[i]);
                        }
                        break;
                    case AnimClipRowTag a:
                        a.Track.Sections = row.Sections!.Sections.Select(s =>
                        {
                            SequenceAnimClipSection src = s.Payload as SequenceAnimClipSection ?? new SequenceAnimClipSection();
                            return new SequenceAnimClipSection
                            {
                                Start = s.Start, End = s.End, Clip = src.Clip, ClipStartTick = src.ClipStartTick, Rate = src.Rate, Loop = src.Loop,
                            };
                        }).ToList();
                        break;
                    case EventsRowTag e:
                        e.Track.Keys = row.Keys!.Keys.Select(k => new SequenceEventKey { Tick = k.Tick, Name = k.Label ?? string.Empty }).ToList();
                        break;
                    case VisibilityRowTag v:
                        v.Track.Sections = row.Sections!.Sections.Select(s => new SequenceVisibilitySection { Start = s.Start, End = s.End }).ToList();
                        break;
                }
            }
        }

        private static SequenceCurve FromFloatCurve(FloatCurve curve)
        {
            var result = new SequenceCurve
            {
                PreExtrapolation = (SequenceExtrapolation)curve.PreExtrapolation,
                PostExtrapolation = (SequenceExtrapolation)curve.PostExtrapolation,
            };
            foreach (CurveKey k in curve.Keys)
            {
                result.Keys.Add(new SequenceKey
                {
                    Tick = k.Tick,
                    Value = k.Value,
                    InSlope = k.InSlope,
                    OutSlope = k.OutSlope,
                    Interpolation = (SequenceInterpolation)k.Interpolation,
                    TangentMode = (SequenceTangentMode)k.TangentMode,
                });
            }
            return result;
        }

        // ---- スナップショット / Undo ----

        public SequenceSnapshot Snapshot()
        {
            Capture();
            return SequenceSnapshot.Take(Asset);
        }

        /// <summary>スナップショットへ戻し、行ツリーを組み直す。</summary>
        public void Restore(SequenceSnapshot snapshot)
        {
            snapshot.ApplyTo(Asset);
            Rebuild();
        }

        private void OnEditStarted()
        {
            if (_rebuilding) { return; }
            _gestureBefore ??= Snapshot();
        }

        private void OnEditEnded(bool cancelled)
        {
            OnEditEnded(cancelled, "Edit");
        }

        private void OnEditEnded(bool cancelled, string label)
        {
            SequenceSnapshot? before = _gestureBefore;
            _gestureBefore = null;
            if (before == null || cancelled || _rebuilding) { return; }
            SequenceSnapshot after = Snapshot();
            if (after.SameAs(before)) { return; }
            EditCommitted?.Invoke(new SequenceEdit(label, before, after));
        }

        /// <summary>構造操作(トラック追加/削除など)を 1 回の編集として行う。前後のスナップショットで Undo 可能。</summary>
        public void Mutate(string label, Action<SequenceAsset> action)
        {
            SequenceSnapshot before = Snapshot();
            action(Asset);
            Rebuild();
            SequenceSnapshot after = Snapshot();
            if (!after.SameAs(before)) { EditCommitted?.Invoke(new SequenceEdit(label, before, after)); }
        }

        // ---- 構造操作 ----

        public SequenceBinding AddPossessable(string name, Guid bindingGuid, ulong entityHint)
        {
            var binding = new SequenceBinding
            {
                Id = Guid.NewGuid(),
                Kind = SequenceBindingKind.Possessable,
                BindingGuid = bindingGuid == Guid.Empty ? Guid.NewGuid() : bindingGuid,
                EntityHint = entityHint,
                Name = name,
            };
            Mutate($"Add binding '{name}'", a => a.Bindings.Add(binding));
            return binding;
        }

        public SequenceBinding AddSpawnable(string name, AssetId prefab)
        {
            var binding = new SequenceBinding { Id = Guid.NewGuid(), Kind = SequenceBindingKind.Spawnable, Name = name, Prefab = prefab };
            Mutate($"Add spawnable '{name}'", a => a.Bindings.Add(binding));
            return binding;
        }

        public void RemoveBinding(SequenceBinding binding) =>
            Mutate($"Remove binding '{binding.Name}'", a => a.RemoveBinding(binding.Id));

        public void RenameBinding(SequenceBinding binding, string name) =>
            Mutate("Rename binding", a => { if (a.FindBinding(binding.Id) is { } b) { b.Name = name; } });

        public bool HasTransformTrack(SequenceBinding binding) => Asset.TransformTracks.Any(t => t.Binding == binding.Id);

        public void AddTransformTrack(SequenceBinding binding)
        {
            if (HasTransformTrack(binding)) { return; }
            Mutate("Add Transform track", a =>
            {
                var t = new SequenceTransformTrack { Binding = binding.Id };
                t.EnsureChannels();
                a.TransformTracks.Add(t);
            });
        }

        public void AddPropertyTrack(SequenceBinding binding, string componentType, string field, SequenceValueKind kind)
        {
            if (Asset.PropertyTracks.Any(t => t.Binding == binding.Id && t.ComponentType == componentType && t.Field == field)) { return; }
            Mutate($"Add track {componentType}.{field}", a =>
            {
                var t = new SequencePropertyTrack { Binding = binding.Id, ComponentType = componentType, Field = field, Kind = kind };
                t.EnsureChannels();
                a.PropertyTracks.Add(t);
            });
        }

        public void AddAnimClipTrack(SequenceBinding binding)
        {
            if (Asset.AnimClipTracks.Any(t => t.Binding == binding.Id)) { return; }
            Mutate("Add Animation track", a => a.AnimClipTracks.Add(new SequenceAnimClipTrack { Binding = binding.Id }));
        }

        public void AddEventTrack(SequenceBinding? binding)
        {
            Guid id = binding?.Id ?? Guid.Empty;
            if (Asset.EventTracks.Any(t => t.Binding == id)) { return; }
            Mutate("Add Events track", a => a.EventTracks.Add(new SequenceEventTrack { Binding = id }));
        }

        public void AddVisibilityTrack(SequenceBinding binding)
        {
            if (Asset.VisibilityTracks.Any(t => t.Binding == binding.Id)) { return; }
            Mutate("Add Visibility track", a => a.VisibilityTracks.Add(new SequenceVisibilityTrack { Binding = binding.Id }));
        }

        /// <summary>行が表すトラック(またはバインディング)を外す。Camera Cuts 行は外せない。</summary>
        public bool RemoveRow(TrackRow row)
        {
            switch (row.Tag)
            {
                case BindingRowTag b when b.Binding != null:
                    RemoveBinding(b.Binding);
                    return true;
                case CurveRowTag c:
                    Mutate($"Remove track '{row.Name}'", a =>
                    {
                        if (c.Transform != null) { a.TransformTracks.Remove(c.Transform); }
                        if (c.Property != null) { a.PropertyTracks.Remove(c.Property); }
                    });
                    return true;
                case CurveGroupRowTag g:
                    Mutate("Remove Transform track", a => a.TransformTracks.Remove(g.Transform));
                    return true;
                case AnimClipRowTag anim:
                    Mutate("Remove Animation track", a => a.AnimClipTracks.Remove(anim.Track));
                    return true;
                case EventsRowTag ev:
                    Mutate("Remove Events track", a => a.EventTracks.Remove(ev.Track));
                    return true;
                case VisibilityRowTag vis:
                    Mutate("Remove Visibility track", a => a.VisibilityTracks.Remove(vis.Track));
                    return true;
            }
            return false;
        }

        public void SetDuration(long duration) => Mutate("Set duration", a => a.Duration = Math.Max(1, duration));

        /// <summary>再生範囲(ワークエリア)。終了に Duration を渡すと「長さに追従」(-1)として保存する。</summary>
        public void SetPlaybackRange(long start, long end)
        {
            Mutate("Set playback range", a =>
            {
                long e = end >= a.Duration ? -1 : Math.Max(end, start + 1);
                a.PlaybackStart = Math.Max(0, Math.Min(start, (e < 0 ? a.Duration : e) - 1));
                a.PlaybackEnd = e;
            });
        }

        /// <summary>ルーラの目印を置く / 消す。</summary>
        public void ToggleMark(long tick)
        {
            Mutate("Toggle mark", a =>
            {
                int i = a.MarkedFrames.FindIndex(m => m.Tick == tick);
                if (i >= 0) { a.MarkedFrames.RemoveAt(i); }
                else { a.MarkedFrames.Add(new SequenceMarkedFrame { Tick = tick }); a.MarkedFrames.Sort((x, y) => x.Tick.CompareTo(y.Tick)); }
            });
        }

        public IReadOnlyList<long> MarkedTicks => Asset.MarkedFrames.Select(m => m.Tick).ToList();

        /// <summary>バインディングの並びを変える(見出し列のドラッグ)。</summary>
        public void MoveBinding(SequenceBinding binding, int newIndex)
        {
            Mutate("Reorder bindings", a =>
            {
                int i = a.Bindings.FindIndex(b => b.Id == binding.Id);
                if (i < 0) { return; }
                SequenceBinding b = a.Bindings[i];
                a.Bindings.RemoveAt(i);
                a.Bindings.Insert(Math.Clamp(newIndex, 0, a.Bindings.Count), b);
            });
        }

        /// <summary>Possessable を別のエンティティへ付け直す(ヒントと名前。Guid は保つ)。</summary>
        public void RebindToEntity(SequenceBinding binding, ulong entityId, string? name)
        {
            Mutate($"Rebind '{binding.Name}'", a =>
            {
                if (a.FindBinding(binding.Id) is not { } b) { return; }
                b.EntityHint = entityId;
                if (!string.IsNullOrEmpty(name)) { b.Name = name; }
            });
        }

        private void ApplyBindingStatus(TrackRow row, SequenceBinding b)
        {
            if (b.Kind == SequenceBindingKind.Spawnable)
            {
                if (!b.Prefab.IsValid) { row.Status = TrackRowStatus.Warning; row.StatusText = "Spawnable に Prefab が設定されていません。"; }
                return;
            }
            if (ValueContext?.ResolveBinding(b) == SequenceBindingState.NotFound)
            {
                row.Status = TrackRowStatus.Warning;
                row.StatusText = $"バインド先のエンティティ({b.EntityHint})がアクティブなレベルにありません。右クリックで付け直せます。";
            }
        }

        // ---- オートキー ----

        private readonly Dictionary<(object Track, int Channel), double> _lastCurrent = new();

        /// <summary>
        /// レベル側でコンポーネントの値が変わったとき(オートキー)。そのエンティティにバインドされた該当トラックについて、
        /// 変わったチャンネルにだけ再生ヘッド位置のキーを打つ。キーがあるチャンネルはカーブの評価値と、無いチャンネルは前回見た現在値と比べる。
        /// 打った数を返す。
        /// </summary>
        public int AutoKeyFromLevel(ulong entityId, string componentType)
        {
            ISequenceValueContext? ctx = ValueContext;
            if (ctx == null) { return 0; }
            int written = 0;
            foreach (TrackRow row in Tracks.AllRows())
            {
                if (row.Tag is not CurveRowTag c || c.Binding == null || c.Binding.EntityHint != entityId || row.IsLocked) { continue; }
                bool matches = c.Transform != null ? componentType == "TransformComponent" : c.Property?.ComponentType == componentType;
                if (!matches) { continue; }
                object trackKey = (object?)c.Transform ?? c.Property!;
                // ReadCurrent はキャッシュを更新するので、比較用の「前回値」は先に退避する。
                var previous = new double?[c.Curves.Length];
                for (int i = 0; i < previous.Length; i++)
                {
                    previous[i] = _lastCurrent.TryGetValue((trackKey, c.ChannelOffset + i), out double p) ? p : null;
                }
                double[]? current = ReadCurrent(c);
                if (current == null) { continue; }
                for (int i = 0; i < c.Curves.Length && i < current.Length; i++)
                {
                    FloatCurve curve = c.Curves[i];
                    (object, int) key = (trackKey, c.ChannelOffset + i);
                    double reference = curve.Keys.Count > 0 ? curve.Evaluate(_playhead) : previous[i] ?? current[i];
                    if (Math.Abs(current[i] - reference) > 1e-4)
                    {
                        using (Tracks.BeginEditScope()) { WriteKey(curve, _playhead, (float)current[i]); }
                        written++;
                    }
                    _lastCurrent[key] = current[i];
                }
            }
            if (written > 0) { ValuesChanged?.Invoke(); }
            return written;
        }


        public void SetRate(uint numerator, uint denominator) =>
            Mutate("Set rate", a => { a.RateNumerator = Math.Max(1, numerator); a.RateDenominator = Math.Max(1, denominator); });

        /// <summary>選択中のカメラカット区間のカメラを差し替える。</summary>
        public int SetCameraOfSelectedCuts(SequenceBinding binding)
        {
            var targets = Tracks.Selection.Where(r => r.Kind == TrackItemKind.Section && r.Row.Tag is CameraCutsRowTag).ToList();
            if (targets.Count == 0) { return 0; }
            using (Tracks.BeginEditScope())
            {
                foreach (TrackItemRef r in targets)
                {
                    if (r.Row.Sections!.TryGetSection((uint)r.Id, out TrackSection s))
                    {
                        r.Row.Sections.SetSection(s with { Label = binding.Name, Payload = binding.Id });
                    }
                }
            }
            return targets.Count;
        }

        /// <summary>選択中のアニメ区間のクリップを差し替える。</summary>
        public int SetClipOfSelectedSections(AssetId clip)
        {
            var targets = Tracks.Selection.Where(r => r.Kind == TrackItemKind.Section && r.Row.Tag is AnimClipRowTag).ToList();
            if (targets.Count == 0) { return 0; }
            using (Tracks.BeginEditScope())
            {
                foreach (TrackItemRef r in targets)
                {
                    if (!r.Row.Sections!.TryGetSection((uint)r.Id, out TrackSection s)) { continue; }
                    SequenceAnimClipSection src = s.Payload as SequenceAnimClipSection ?? new SequenceAnimClipSection();
                    var payload = new SequenceAnimClipSection { Clip = clip, ClipStartTick = src.ClipStartTick, Rate = src.Rate, Loop = src.Loop };
                    r.Row.Sections.SetSection(s with { Label = ClipLabel(payload), Payload = payload });
                }
            }
            return targets.Count;
        }

        // ---- カーブエディタ連動 ----

        private void OnRowSelectionChanged()
        {
            if (_rebuilding) { return; }
            ShowCurvesFor(Tracks.FocusedRow);
        }

        /// <summary>行のカーブ束をカーブエディタへ載せる(カーブを持たない行なら空にする)。</summary>
        public void ShowCurvesFor(TrackRow? row)
        {
            Curves.ClearTracks();
            FloatCurve[]? curves = null;
            string[]? names = null;
            if (row?.Tag is CurveRowTag c) { curves = c.Curves; names = c.ChannelNames; }
            else if (row?.Tag is CurveGroupRowTag g) { curves = g.Curves; names = g.ChannelNames; }
            if (curves != null && names != null)
            {
                for (int i = 0; i < curves.Length; i++)
                {
                    Curves.AddTrack(curves[i], names[i], i % 3);
                }
                Curves.FrameAll();
            }
        }

        /// <summary>展開状態を覚える(Rebuild で引き継ぐ)。ビューが行の展開変更時に呼ぶ。</summary>
        public void RememberExpansion()
        {
            foreach (TrackRow row in Tracks.Rows)
            {
                if (row.Tag is BindingRowTag { Binding: { } b })
                {
                    _expanded[b.Id] = row.IsExpanded;
                    foreach (TrackRow child in row.Children)
                    {
                        if (child.Tag is CurveGroupRowTag) { _expanded[TransformKey(b.Id)] = child.IsExpanded; }
                    }
                }
            }
        }

        private static Guid TransformKey(Guid binding)
        {
            byte[] bytes = binding.ToByteArray();
            bytes[0] ^= 0x5A; // バインディング Id と衝突しない派生キー
            return new Guid(bytes);
        }

        // ---- 見出し列の値欄(IChannelValueSource) ----

        private long _playhead;
        private IDisposable? _channelEdit;

        /// <summary>レベルとスキーマの窓口(現在値・列挙項目)。null なら評価値だけで動く。</summary>
        public ISequenceValueContext? ValueContext { get; set; }

        /// <summary>Property トラックの名前を照合するスキーマ(null = 照合しない)。設定後は <see cref="Rebuild"/> で反映。</summary>
        public TypeRegistry? Schema { get; set; }

        /// <summary>Rebuild で alias により現行名へ書き換えたトラックがあった(ホストは dirty にする)。</summary>
        public event Action? RenamesResolved;

        /// <summary>行が表す Property トラックの照合結果(照合していなければ null)。</summary>
        public SequencePropertyResolution? ResolutionOf(TrackRow row) =>
            row.Tag is CurveRowTag { Property: { } p } && _resolutions.TryGetValue(p, out SequencePropertyResolution r) ? r : null;

        private readonly Dictionary<SequencePropertyTrack, SequencePropertyResolution> _resolutions = new();

        /// <summary>スキーマ照合。alias は書き換え(Undo 対象外 = レベルのロード時解決と同じ扱い)、欠落 / 型不一致は行の状態にする。</summary>
        private void ResolveProperties()
        {
            _resolutions.Clear();
            TypeRegistry? schema = Schema;
            if (schema == null) { return; }
            bool renamed = false;
            foreach (SequencePropertyTrack t in Asset.PropertyTracks)
            {
                SequencePropertyResolution r = SequencePropertyResolver.Resolve(schema, t);
                if (SequencePropertyResolver.ApplyRename(t, r)) { renamed = true; }
                _resolutions[t] = r;
            }
            if (renamed) { RenamesResolved?.Invoke(); }
        }

        private static (TrackRowStatus Status, string? Text) StatusOf(in SequencePropertyResolution r) => r.Status switch
        {
            SequencePropertyStatus.Ok => (TrackRowStatus.Normal, null),
            SequencePropertyStatus.Renamed => (TrackRowStatus.Normal, r.Message),
            SequencePropertyStatus.KindMismatch => (TrackRowStatus.Warning, r.Message),
            _ => (TrackRowStatus.Error, r.Message),
        };

        /// <summary>参照切れ / 型不一致のトラックを別のフィールドへ付け替える(キーは保持。型が変わればチャンネル数を揃える)。</summary>
        public void RetargetPropertyTrack(SequencePropertyTrack track, string componentType, string field, SequenceValueKind kind)
        {
            Mutate($"Retarget to {componentType}.{field}", a =>
            {
                SequencePropertyTrack? t = a.PropertyTracks.Find(x => ReferenceEquals(x, track));
                if (t == null) { return; }
                t.ComponentType = componentType;
                t.Field = field;
                t.Kind = kind;
                t.EnsureChannels();
            });
        }

        /// <summary>再生ヘッド(tick)。値欄の評価位置。VM が流し込む。</summary>
        public long Playhead
        {
            get => _playhead;
            set { if (_playhead != value) { _playhead = value; ValuesChanged?.Invoke(); } }
        }

        public event Action? ValuesChanged;

        public IReadOnlyList<ChannelValueInfo> ChannelsOf(TrackRow row, long playhead)
        {
            if (row.Tag is not CurveRowTag c) { return Array.Empty<ChannelValueInfo>(); }
            var list = new ChannelValueInfo[c.Curves.Length];
            bool multi = c.Curves.Length > 1;
            double[]? current = ReadCurrent(c);
            SequenceValueKind kind = c.Property?.Kind ?? SequenceValueKind.Float;
            IReadOnlyList<SequenceEnumEntry>? entries = kind == SequenceValueKind.Enum && c.Property != null ? ValueContext?.EnumEntries(c.Property) : null;
            string[]? names = entries?.Select(e => e.Name).ToArray();
            double[]? values = entries?.Select(e => (double)e.Value).ToArray();
            for (int i = 0; i < c.Curves.Length; i++)
            {
                FloatCurve curve = c.Curves[i];
                ChannelKeyState state = curve.Keys.Count == 0 ? ChannelKeyState.None
                    : FindKeyAt(curve, playhead) >= 0 ? ChannelKeyState.Keyed : ChannelKeyState.Animated;
                // キーが無いチャンネルは「レベル上の今の値」を見せる(シーケンスが駆動していない = 実体の値)。キーがあればカーブが真実。
                double value = curve.Keys.Count == 0 && current != null && i < current.Length ? current[i] : curve.Evaluate(playhead);
                ChannelValueKind input = kind switch
                {
                    SequenceValueKind.Bool => ChannelValueKind.Toggle,
                    SequenceValueKind.Enum when names != null => ChannelValueKind.Choice,
                    _ => ChannelValueKind.Number,
                };
                bool step = curve.IsStepOnly;
                list[i] = new ChannelValueInfo(c.ChannelNames[i], value, state, multi ? i : -1, step ? "0" : "0.###", step ? 1 : 0.01, input, names, values);
            }
            return list;
        }

        /// <summary>行のトラックについて、レベル上のエンティティが今持っている値(チャンネル順)。取れなければ null。</summary>
        private double[]? ReadCurrent(CurveRowTag c)
        {
            ISequenceValueContext? ctx = ValueContext;
            if (ctx == null || c.Binding == null) { return null; }
            double[]? result = null;
            if (c.Transform != null && ctx.TryReadCurrentTransform(c.Binding, out double[] all))
            {
                result = new double[c.Curves.Length];
                for (int i = 0; i < result.Length && c.ChannelOffset + i < all.Length; i++) { result[i] = all[c.ChannelOffset + i]; }
            }
            else if (c.Property != null && ctx.TryReadCurrent(c.Binding, c.Property, out double[] values)) { result = values; }
            if (result != null)
            {
                object trackKey = (object?)c.Transform ?? c.Property!;
                for (int i = 0; i < result.Length; i++) { _lastCurrent[(trackKey, c.ChannelOffset + i)] = result[i]; }
            }
            return result;
        }

        public void BeginChannelEdit(TrackRow row, int channel)
        {
            _channelEdit?.Dispose();
            _channelEdit = Tracks.BeginEditScope();
        }

        public void SetChannelValue(TrackRow row, int channel, long playhead, double value)
        {
            if (row.Tag is not CurveRowTag c || channel < 0 || channel >= c.Curves.Length || row.IsLocked) { return; }
            bool opened = _channelEdit == null;
            if (opened) { _channelEdit = Tracks.BeginEditScope(); }
            WriteKey(c.Curves[channel], playhead, (float)value);
            if (opened) { _channelEdit!.Dispose(); _channelEdit = null; }
            ValuesChanged?.Invoke();
        }

        public void EndChannelEdit(TrackRow row, int channel)
        {
            _channelEdit?.Dispose();
            _channelEdit = null;
        }

        public void ToggleChannelKey(TrackRow row, int channel, long playhead)
        {
            if (row.Tag is not CurveRowTag c || channel < 0 || channel >= c.Curves.Length || row.IsLocked) { return; }
            FloatCurve curve = c.Curves[channel];
            using (Tracks.BeginEditScope())
            {
                int i = FindKeyAt(curve, playhead);
                if (i >= 0) { curve.RemoveKey(curve.Keys[i].Id); }
                else
                {
                    // 最初のキーはレベル上の今の値で打つ(空カーブの評価値 0 ではない)。
                    double[]? current = curve.Keys.Count == 0 ? ReadCurrent(c) : null;
                    float value = current != null && channel < current.Length ? (float)current[channel] : curve.Evaluate(playhead);
                    curve.AddKey(playhead, value);
                }
            }
            ValuesChanged?.Invoke();
        }

        /// <summary>再生ヘッド位置のキーを打つ / 更新する(補間・タンジェントモードは既存キーのものを保つ)。</summary>
        private static void WriteKey(FloatCurve curve, long tick, float value)
        {
            int i = FindKeyAt(curve, tick);
            if (i >= 0) { curve.SetKey(curve.Keys[i].WithValue(value)); }
            else { curve.AddKey(tick, value); }
        }

        private static int FindKeyAt(FloatCurve curve, long tick)
        {
            IReadOnlyList<CurveKey> keys = curve.Keys;
            int lo = 0, hi = keys.Count - 1;
            while (lo <= hi)
            {
                int mid = (lo + hi) >> 1;
                long t = keys[mid].Tick;
                if (t == tick) { return mid; }
                if (t < tick) { lo = mid + 1; } else { hi = mid - 1; }
            }
            return -1;
        }
    }

    /// <summary>Asset の全内容の深いコピー(Undo の memento)。</summary>
    public sealed class SequenceSnapshot
    {
        private uint _rateNum, _rateDen;
        private long _duration, _playStart, _playEnd;
        private List<SequenceMarkedFrame> _marks = new();
        private List<SequenceBinding> _bindings = new();
        private List<SequenceCameraCut> _cuts = new();
        private List<SequenceTransformTrack> _transforms = new();
        private List<SequencePropertyTrack> _properties = new();
        private List<SequenceAnimClipTrack> _anims = new();
        private List<SequenceEventTrack> _events = new();
        private List<SequenceVisibilityTrack> _visibilities = new();

        public static SequenceSnapshot Take(SequenceAsset a) => new()
        {
            _rateNum = a.RateNumerator,
            _rateDen = a.RateDenominator,
            _duration = a.Duration,
            _playStart = a.PlaybackStart,
            _playEnd = a.PlaybackEnd,
            _marks = a.MarkedFrames.Select(m => new SequenceMarkedFrame { Tick = m.Tick, Label = m.Label }).ToList(),
            _bindings = a.Bindings.Select(CloneBinding).ToList(),
            _cuts = a.CameraCuts.Select(c => new SequenceCameraCut { Start = c.Start, End = c.End, Binding = c.Binding }).ToList(),
            _transforms = a.TransformTracks.Select(t => new SequenceTransformTrack { Binding = t.Binding, Channels = t.Channels.Select(CloneCurve).ToList() }).ToList(),
            _properties = a.PropertyTracks.Select(t => new SequencePropertyTrack
            {
                Binding = t.Binding, ComponentType = t.ComponentType, Field = t.Field, Kind = t.Kind, Channels = t.Channels.Select(CloneCurve).ToList(),
            }).ToList(),
            _anims = a.AnimClipTracks.Select(t => new SequenceAnimClipTrack
            {
                Binding = t.Binding,
                Sections = t.Sections.Select(s => new SequenceAnimClipSection { Start = s.Start, End = s.End, Clip = s.Clip, ClipStartTick = s.ClipStartTick, Rate = s.Rate, Loop = s.Loop }).ToList(),
            }).ToList(),
            _events = a.EventTracks.Select(t => new SequenceEventTrack
            {
                Binding = t.Binding, Keys = t.Keys.Select(k => new SequenceEventKey { Tick = k.Tick, Name = k.Name }).ToList(),
            }).ToList(),
            _visibilities = a.VisibilityTracks.Select(t => new SequenceVisibilityTrack
            {
                Binding = t.Binding, Sections = t.Sections.Select(s => new SequenceVisibilitySection { Start = s.Start, End = s.End }).ToList(),
            }).ToList(),
        };

        /// <summary>Asset の内容をこのスナップショットで置き換える(スナップショット自身は不変のまま = 再度コピーする)。</summary>
        public void ApplyTo(SequenceAsset a)
        {
            SequenceSnapshot copy = TakeOf(this);
            a.RateNumerator = copy._rateNum;
            a.RateDenominator = copy._rateDen;
            a.Duration = copy._duration;
            a.PlaybackStart = copy._playStart;
            a.PlaybackEnd = copy._playEnd;
            a.MarkedFrames = copy._marks;
            a.Bindings = copy._bindings;
            a.CameraCuts = copy._cuts;
            a.TransformTracks = copy._transforms;
            a.PropertyTracks = copy._properties;
            a.AnimClipTracks = copy._anims;
            a.EventTracks = copy._events;
            a.VisibilityTracks = copy._visibilities;
        }

        private static SequenceSnapshot TakeOf(SequenceSnapshot s)
        {
            var tmp = new SequenceAsset();
            tmp.RateNumerator = s._rateNum;
            tmp.RateDenominator = s._rateDen;
            tmp.Duration = s._duration;
            tmp.PlaybackStart = s._playStart;
            tmp.PlaybackEnd = s._playEnd;
            tmp.MarkedFrames = s._marks;
            tmp.Bindings = s._bindings;
            tmp.CameraCuts = s._cuts;
            tmp.TransformTracks = s._transforms;
            tmp.PropertyTracks = s._properties;
            tmp.AnimClipTracks = s._anims;
            tmp.EventTracks = s._events;
            tmp.VisibilityTracks = s._visibilities;
            return Take(tmp);
        }

        /// <summary>内容が同じか(ジェスチャで何も変わらなかったときに Undo を積まないための判定)。</summary>
        public bool SameAs(SequenceSnapshot other) => Fingerprint() == other.Fingerprint();

        private string Fingerprint()
        {
            var sb = new System.Text.StringBuilder();
            sb.Append(_rateNum).Append('/').Append(_rateDen).Append(':').Append(_duration).Append(':').Append(_playStart).Append('-').Append(_playEnd).Append('|');
            foreach (SequenceMarkedFrame m in _marks) { sb.Append('m').Append(m.Tick).Append(m.Label).Append(';'); }
            foreach (SequenceBinding b in _bindings) { sb.Append(b.Id).Append(b.Kind).Append(b.BindingGuid).Append(b.EntityHint).Append(b.Name).Append(b.Prefab).Append(';'); }
            foreach (SequenceCameraCut c in _cuts) { sb.Append(c.Start).Append('-').Append(c.End).Append(c.Binding).Append(';'); }
            foreach (SequenceTransformTrack t in _transforms) { sb.Append(t.Binding); foreach (SequenceCurve c in t.Channels) { AppendCurve(sb, c); } }
            foreach (SequencePropertyTrack t in _properties) { sb.Append(t.Binding).Append(t.Path).Append(t.Kind); foreach (SequenceCurve c in t.Channels) { AppendCurve(sb, c); } }
            foreach (SequenceAnimClipTrack t in _anims) { sb.Append(t.Binding); foreach (SequenceAnimClipSection s in t.Sections) { sb.Append(s.Start).Append('-').Append(s.End).Append(s.Clip).Append(s.ClipStartTick).Append(s.Rate).Append(s.Loop).Append(';'); } }
            foreach (SequenceEventTrack t in _events) { sb.Append(t.Binding); foreach (SequenceEventKey k in t.Keys) { sb.Append(k.Tick).Append(k.Name).Append(';'); } }
            foreach (SequenceVisibilityTrack t in _visibilities) { sb.Append(t.Binding); foreach (SequenceVisibilitySection s in t.Sections) { sb.Append(s.Start).Append('-').Append(s.End).Append(';'); } }
            return sb.ToString();
        }

        private static void AppendCurve(System.Text.StringBuilder sb, SequenceCurve c)
        {
            sb.Append('[').Append(c.PreExtrapolation).Append(c.PostExtrapolation);
            foreach (SequenceKey k in c.Keys) { sb.Append(k.Tick).Append(',').Append(k.Value).Append(',').Append(k.InSlope).Append(',').Append(k.OutSlope).Append(',').Append(k.Interpolation).Append(k.TangentMode).Append(';'); }
            sb.Append(']');
        }

        private static SequenceBinding CloneBinding(SequenceBinding b) => new()
        {
            Id = b.Id, Kind = b.Kind, BindingGuid = b.BindingGuid, EntityHint = b.EntityHint, Name = b.Name, Prefab = b.Prefab,
        };

        private static SequenceCurve CloneCurve(SequenceCurve c) => new()
        {
            PreExtrapolation = c.PreExtrapolation,
            PostExtrapolation = c.PostExtrapolation,
            Keys = c.Keys.Select(k => new SequenceKey
            {
                Tick = k.Tick, Value = k.Value, InSlope = k.InSlope, OutSlope = k.OutSlope, Interpolation = k.Interpolation, TangentMode = k.TangentMode,
            }).ToList(),
        };
    }
}
