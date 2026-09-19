using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Text;
using ZenEditor.Core.Assets;
using ZenEditor.Generated.Cpp;
using ZenEditor.Reflection;

namespace ZenEditor.Sequence.Cook
{
    /// <summary>
    /// <see cref="SequenceAsset"/> を cook する: 編集表現 → 平坦な <c>SequenceProduct</c>(ZPRB)。
    /// <list type="bullet">
    ///   <item>バインディング Guid → u16 slot、コンポーネント/フィールド名 → FNV-1a(C++ HashReflectedName と同値)。</item>
    ///   <item>キーは tick 昇順・同時刻は後勝ちで正規化。区間は長さ 1 以上へ詰め、カメラカットは重なりを警告して落とす。</item>
    ///   <item>存在しないバインディングを指すトラックは警告して落とす(黙って別スロットへ吸い込まない)。</item>
    ///   <item>書き込み先マニフェスト(writeTargets)を列挙する(評価せずに復元対象が分かる)。</item>
    ///   <item>Import: Spawnable の Prefab と AnimClip(Hard)。ランタイムの汎用ローダが追従ロードする。</item>
    /// </list>
    /// </summary>
    public sealed class SequenceCooker : AssetCooker<SequenceAsset>
    {
        /// <summary>変換閉包 = この cooker のコード + product レイアウト。レイアウトが変わると自動で stale になる。</summary>
        public override string CacheStamp => $"SequenceCooker/1/{SequenceProductWriter.ProductVersion:X8}";

        public const ushort NoSlot = 0xFFFF;

        private readonly Func<TypeRegistry?> _schema;

        public SequenceCooker(IAssetTypeRegistry types) : this(types, () => null) { }

        /// <param name="schema">Property トラックの名前解決に使うスキーマ(遅延。null = 解決せずに名前をそのまま焼く)。</param>
        public SequenceCooker(IAssetTypeRegistry types, Func<TypeRegistry?> schema) : base(types) => _schema = schema;

        public override AssetCookResult Cook(SequenceAsset asset, AssetCookContext context)
        {
            if (!AssetFile.TryReadHeader(context.AssetFilePath, out AssetFileHeader src))
            {
                return AssetCookResult.Fail($"Could not read source header '{context.AssetFilePath}'.");
            }
            var warnings = new List<string>();
            SequenceProductWriter product = Build(asset, warnings, out List<AssetId> imports, _schema());
            byte[] payload = product.Build();

            var header = new AssetFileHeader
            {
                AssetId = src.AssetId,
                AssetTypeId = src.AssetTypeId,
                SchemaVersion = SequenceProductWriter.ProductVersion,
                IsProduct = true,
            };
            header.Imports.AddRange(imports.Where(id => id.IsValid).Distinct().Select(id => new AssetImport(id, AssetRefKind.Hard)));

            string? directory = Path.GetDirectoryName(context.OutputPath);
            if (!string.IsNullOrEmpty(directory)) { Directory.CreateDirectory(directory); }
            File.WriteAllBytes(context.OutputPath, AssetFile.ToBytes(header, payload));
            return AssetCookResult.Ok(imports.Where(id => id.IsValid).Distinct().ToList(), warnings.ToArray());
        }

        /// <summary>編集表現 → product writer(ファイル I/O なし。テストとプレビューがここを共有する)。</summary>
        public static SequenceProductWriter Build(SequenceAsset asset, List<string> warnings, out List<AssetId> imports, TypeRegistry? schema = null)
        {
            imports = new List<AssetId>();
            var w = new SequenceProductWriter
            {
                RateNumerator = asset.RateNumerator == 0 ? 30u : asset.RateNumerator,
                RateDenominator = asset.RateDenominator == 0 ? 1u : asset.RateDenominator,
                Duration = Math.Max(0, asset.Duration),
            };
            if (asset.RateNumerator == 0 || asset.RateDenominator == 0) { warnings.Add("レートが 0 なので 30/1 として cook しました。"); }

            // ---- バインディング → slot ----
            var slotOf = new Dictionary<Guid, ushort>();
            foreach (SequenceBinding b in asset.Bindings)
            {
                if (b.Id == Guid.Empty || slotOf.ContainsKey(b.Id))
                {
                    warnings.Add($"バインディング '{b.Name}' の Id が空か重複しています(無視しました)。");
                    continue;
                }
                if (slotOf.Count >= NoSlot)
                {
                    warnings.Add("バインディングが多すぎます(65535 まで)。");
                    break;
                }
                slotOf[b.Id] = (ushort)slotOf.Count;
                w.Bindings.Add(new SequenceProductBindingData
                {
                    BindingGuid = b.Kind == SequenceBindingKind.Possessable ? ToProductGuid(b.BindingGuid) : default,
                    Prefab = b.Kind == SequenceBindingKind.Spawnable ? b.Prefab : default,
                    Name = b.Name ?? string.Empty,
                    Kind = (byte)b.Kind,
                });
                if (b.Kind == SequenceBindingKind.Spawnable)
                {
                    if (b.Prefab.IsValid) { imports.Add(b.Prefab); }
                    else { warnings.Add($"Spawnable '{b.Name}' に Prefab が設定されていません。"); }
                }
                else if (b.BindingGuid == Guid.Empty)
                {
                    warnings.Add($"Possessable '{b.Name}' の BindingGuid が空です(実行時に解決できず no-op になります)。");
                }
            }

            bool TrySlot(Guid binding, string what, out ushort slot)
            {
                if (slotOf.TryGetValue(binding, out slot)) { return true; }
                warnings.Add($"{what} が存在しないバインディング({binding:D})を指しています(落としました)。");
                return false;
            }

            var targets = new HashSet<(uint Type, uint Field, ushort Slot, byte Kind)>();

            // ---- カメラカット(重なり禁止・start 昇順) ----
            long lastEnd = long.MinValue;
            foreach (SequenceCameraCut cut in asset.CameraCuts.OrderBy(c => c.Start))
            {
                if (!TrySlot(cut.Binding, "カメラカット", out ushort slot)) { continue; }
                long start = cut.Start, end = Math.Max(cut.End, cut.Start + 1);
                if (start < lastEnd)
                {
                    warnings.Add($"カメラカット {start}..{end} が前の区間と重なっています(開始を {lastEnd} へ詰めました)。");
                    start = lastEnd;
                    if (end <= start) { continue; }
                }
                w.CameraCuts.Add(new SequenceProductCameraCutData { Start = start, End = end, Slot = slot });
                lastEnd = end;
                targets.Add((0, 0, NoSlot, 4));
            }

            // ---- Transform ----
            foreach (SequenceTransformTrack t in asset.TransformTracks)
            {
                if (!TrySlot(t.Binding, "Transform トラック", out ushort slot)) { continue; }
                t.EnsureChannels();
                uint curveStart = (uint)w.Curves.Count;
                foreach (SequenceCurve c in t.Channels) { AppendCurve(w, c, stepOnly: false); }
                w.TransformTracks.Add(new SequenceProductTransformTrackData { Slot = slot, CurveStart = curveStart });
                targets.Add((0, 0, slot, 1));
            }

            // ---- Property ----
            foreach (SequencePropertyTrack t in asset.PropertyTracks)
            {
                if (!TrySlot(t.Binding, $"Property トラック '{t.Path}'", out ushort slot)) { continue; }
                if (string.IsNullOrEmpty(t.ComponentType) || string.IsNullOrEmpty(t.Field))
                {
                    warnings.Add("Property トラックにコンポーネント型かフィールド名がありません(落としました)。");
                    continue;
                }
                if (schema != null)
                {
                    // スキーマ照合: alias は現行名へ(ハッシュは現行名で焼く)、欠落は警告して焼く(実行時 no-op)、型不一致は落とす。
                    SequencePropertyResolution r = SequencePropertyResolver.Resolve(schema, t);
                    if (r.Status == SequencePropertyStatus.KindMismatch)
                    {
                        warnings.Add($"Property トラック '{t.Path}': {r.Message}(落としました)");
                        continue;
                    }
                    if (!r.IsResolved) { warnings.Add($"Property トラック '{t.Path}': {r.Message}(実行時は no-op になります)"); }
                    SequencePropertyResolver.ApplyRename(t, r);
                }
                t.EnsureChannels();
                uint curveStart = (uint)w.Curves.Count;
                bool step = SequencePropertyTrack.IsStepOnly(t.Kind);
                foreach (SequenceCurve c in t.Channels) { AppendCurve(w, c, step); }
                uint typeId = Fnv1a(t.ComponentType), fieldId = Fnv1a(t.Field); // コンポーネント型/フィールド ID(アセット型 ID ではない)
                w.PropertyTracks.Add(new SequenceProductPropertyTrackData
                {
                    Slot = slot,
                    ComponentTypeId = typeId,
                    FieldId = fieldId,
                    ValueKind = (byte)t.Kind,
                    CurveStart = curveStart,
                    CurveCount = (uint)t.Channels.Count,
                    Path = t.Path,
                });
                targets.Add((typeId, fieldId, slot, 0));
            }

            // ---- AnimClip ----
            foreach (SequenceAnimClipTrack t in asset.AnimClipTracks)
            {
                if (!TrySlot(t.Binding, "AnimClip トラック", out ushort slot)) { continue; }
                foreach (SequenceAnimClipSection s in t.Sections.OrderBy(s => s.Start))
                {
                    if (!s.Clip.IsValid)
                    {
                        warnings.Add($"AnimClip 区間 {s.Start}..{s.End} にクリップが設定されていません(落としました)。");
                        continue;
                    }
                    w.AnimClipSections.Add(new SequenceProductAnimClipSectionData
                    {
                        Start = s.Start,
                        End = Math.Max(s.End, s.Start + 1),
                        Clip = s.Clip,
                        ClipStartTick = s.ClipStartTick,
                        Rate = s.Rate,
                        Slot = slot,
                        Loop = (byte)(s.Loop ? 1 : 0),
                    });
                    imports.Add(s.Clip);
                }
                targets.Add((0, 0, slot, 3));
            }

            // ---- Event(tick 昇順・全トラック合流) ----
            var events = new List<SequenceProductEventData>();
            foreach (SequenceEventTrack t in asset.EventTracks)
            {
                ushort slot = NoSlot;
                if (t.Binding != Guid.Empty && !TrySlot(t.Binding, "Event トラック", out slot)) { continue; }
                foreach (SequenceEventKey k in t.Keys)
                {
                    events.Add(new SequenceProductEventData { Tick = k.Tick, NameHash = Fnv1a(k.Name ?? string.Empty), Name = k.Name ?? string.Empty, Slot = slot });
                }
            }
            w.Events.AddRange(events.OrderBy(e => e.Tick));

            // ---- Visibility ----
            foreach (SequenceVisibilityTrack t in asset.VisibilityTracks)
            {
                if (!TrySlot(t.Binding, "Visibility トラック", out ushort slot)) { continue; }
                long prevEnd = long.MinValue;
                foreach (SequenceVisibilitySection s in t.Sections.OrderBy(s => s.Start))
                {
                    long start = Math.Max(s.Start, prevEnd), end = Math.Max(s.End, s.Start + 1);
                    if (end <= start) { continue; }
                    w.VisibilitySections.Add(new SequenceProductVisibilitySectionData { Start = start, End = end, Slot = slot });
                    prevEnd = end;
                }
                targets.Add((0, 0, slot, 2));
            }

            foreach ((uint type, uint field, ushort slot, byte kind) in targets.OrderBy(t => t.Kind).ThenBy(t => t.Slot).ThenBy(t => t.Type).ThenBy(t => t.Field))
            {
                w.WriteTargets.Add(new SequenceProductWriteTargetData { ComponentTypeId = type, FieldId = field, Slot = slot, Kind = kind });
            }
            return w;
        }

        private static void AppendCurve(SequenceProductWriter w, SequenceCurve curve, bool stepOnly)
        {
            uint keyStart = (uint)w.Keys.Count;
            // tick 昇順・同時刻は後勝ち(編集表現側の保証に頼らない)。
            var byTick = new SortedDictionary<long, SequenceKey>();
            foreach (SequenceKey k in curve.Keys) { byTick[k.Tick] = k; }
            foreach (SequenceKey k in byTick.Values)
            {
                w.Keys.Add(new SequenceProductKeyData
                {
                    Tick = k.Tick,
                    Value = k.Value,
                    TanIn = k.InSlope,
                    TanOut = k.OutSlope,
                    Interp = stepOnly ? (byte)SequenceInterpolation.Constant : (byte)k.Interpolation,
                });
            }
            w.Curves.Add(new SequenceProductCurveData
            {
                KeyStart = keyStart,
                KeyCount = (uint)byTick.Count,
                PreExtrapolation = (byte)curve.PreExtrapolation,
                PostExtrapolation = (byte)curve.PostExtrapolation,
            });
        }

        /// <summary>C++ <c>HashReflectedName</c> と同じ FNV-1a 32bit(UTF-8 バイト列)。</summary>
        public static uint Fnv1a(string text)
        {
            uint hash = 2166136261u;
            foreach (byte b in Encoding.UTF8.GetBytes(text))
            {
                hash = (hash ^ b) * 16777619u;
            }
            return hash;
        }

        /// <summary>System.Guid → product の Guid(u64×2 LE = AssetId と同レイアウト)。</summary>
        public static AssetId ToProductGuid(Guid guid)
        {
            Span<byte> bytes = stackalloc byte[16];
            guid.TryWriteBytes(bytes);
            return new AssetId(
                System.Buffers.Binary.BinaryPrimitives.ReadUInt64LittleEndian(bytes[..8]),
                System.Buffers.Binary.BinaryPrimitives.ReadUInt64LittleEndian(bytes[8..]));
        }
    }
}
