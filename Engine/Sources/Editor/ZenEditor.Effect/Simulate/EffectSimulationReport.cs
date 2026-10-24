using System;
using System.Collections.Generic;
using System.Linq;
using System.Text.Json;
using ZenEditor.Effect.Compile;
using ZenEditor.Mathematics;

namespace ZenEditor.Effect.Simulate
{
    /// <summary>Part 1 つの要約(全サンプルを通して)。</summary>
    public sealed record EffectSimulatedPart(
        int Index, int Capacity, int MaxAlive, int FinalAlive, long TotalSpawned, long NanParticles, int FramesAtCapacity,
        Vector3? BoundsMin, Vector3? BoundsMax);

    public sealed record EffectSimulatedChannel(int Index, long Written, long Overflow, long DroppedByGeneration);

    /// <summary>
    /// ランタイムの <c>effect.record</c> が書いた JSON(Entry/Private/EffectConsole.cpp の WriteRecording)を集計し、診断にする
    /// (EffectSystem.md §6 の effect.simulate)。診断は AI と人間が次の手を決められる形(何が・どれだけ・どう直すか)にする。
    /// </summary>
    public sealed class EffectSimulationReport
    {
        public int Samples { get; private init; }
        public double SimulatedSeconds { get; private init; }
        public IReadOnlyList<EffectSimulatedPart> Parts { get; private init; } = Array.Empty<EffectSimulatedPart>();
        public IReadOnlyList<EffectSimulatedChannel> Channels { get; private init; } = Array.Empty<EffectSimulatedChannel>();
        public List<EffectDiagnostic> Diagnostics { get; } = new();

        public bool HasErrors => Diagnostics.Any(d => d.Severity == EffectDiagnosticSeverity.Error);

        /// <param name="hasSceneDepth">レベル付きで回したか(無ければ深度衝突・衝突イベントは起きないのが正しい)。</param>
        /// <param name="layout">
        /// cook と同じ並びの解析結果(参照から展開した Part / Channel の名前と合成した bounds。EffectSystem.md §1-1)。
        /// null なら資産の有効な Part と Channel の並びで名前を付ける(参照が無い Effect と同じ)。
        /// </param>
        public static EffectSimulationReport Analyze(string json, EffectAsset asset, bool hasSceneDepth, Compile.EffectCompileResult? layout = null)
        {
            using JsonDocument doc = JsonDocument.Parse(json);
            JsonElement samples = doc.RootElement.GetProperty("samples");

            var parts = new List<PartAccumulator>();
            var channels = new List<EffectSimulatedChannel>();
            int count = 0;
            double lastTime = 0.0;
            foreach (JsonElement sample in samples.EnumerateArray())
            {
                count++;
                lastTime = sample.GetProperty("time").GetDouble();
                int p = 0;
                foreach (JsonElement part in sample.GetProperty("parts").EnumerateArray())
                {
                    if (parts.Count <= p)
                    {
                        parts.Add(new PartAccumulator { Index = p });
                    }
                    parts[p].Add(part);
                    p++;
                }
                int c = 0;
                foreach (JsonElement channel in sample.GetProperty("channels").EnumerateArray())
                {
                    long written = channel.GetProperty("written").GetInt64();
                    long overflow = channel.GetProperty("overflow").GetInt64();
                    long dropped = channel.GetProperty("droppedByGeneration").GetInt64();
                    if (channels.Count <= c)
                    {
                        channels.Add(new EffectSimulatedChannel(c, 0, 0, 0));
                    }
                    EffectSimulatedChannel old = channels[c];
                    channels[c] = old with
                    {
                        Written = old.Written + written,
                        Overflow = old.Overflow + overflow,
                        DroppedByGeneration = old.DroppedByGeneration + dropped,
                    };
                    c++;
                }
            }

            var report = new EffectSimulationReport
            {
                Samples = count,
                SimulatedSeconds = lastTime,
                Parts = parts.Select(a => a.ToSummary()).ToList(),
                Channels = channels,
            };
            report.Diagnose(asset, hasSceneDepth, layout);
            return report;
        }

        private void Diagnose(EffectAsset asset, bool hasSceneDepth, Compile.EffectCompileResult? layout)
        {
            if (Samples == 0)
            {
                Diagnostics.Add(EffectDiagnostic.Error("統計が 1 つも取れませんでした(ランタイムで Effect が結線されなかった可能性)。",
                    hint: "effect.compile でエラーが無いか、cook が成功しているかを確認してください。"));
                return;
            }
            // cook と同じ並び(参照から展開した Part は「参照名/Part 名」で、スタック上の位置は持たない)。
            List<(EffectPart Part, string Name, bool Direct)> order = layout != null
                ? layout.Parts.Select(p => (p.Plan.Part, p.DisplayName, p.Placement == null)).ToList()
                : asset.Parts.Where(p => p.Enabled).Select(p => (p, p.Name, true)).ToList();
            Vector3 boundsMin = layout?.BoundsMin ?? asset.BoundsMin;
            Vector3 boundsMax = layout?.BoundsMax ?? asset.BoundsMax;
            foreach (EffectSimulatedPart part in Parts)
            {
                EffectPart? source = part.Index < order.Count ? order[part.Index].Part : null;
                string name = part.Index < order.Count ? order[part.Index].Name : $"#{part.Index}";
                Guid? id = part.Index < order.Count && order[part.Index].Direct ? source?.Id : null;
                if (part.NanParticles > 0)
                {
                    Diagnostics.Add(EffectDiagnostic.Error(
                        $"Part '{name}': 位置が NaN / Inf の粒がのべ {part.NanParticles} 個ありました。", part: id,
                        hint: "0 除算や正規化(normalize(0))をしているモジュールが無いか確認してください。"));
                }
                if (part.FramesAtCapacity > 0)
                {
                    Diagnostics.Add(EffectDiagnostic.Warning(
                        $"Part '{name}': {part.FramesAtCapacity} フレームで容量 {part.Capacity} に達しました(新しい粒が生まれない)。", part: id,
                        hint: $"Capacity を {NextCapacity(part.MaxAlive)} 程度へ上げるか、寿命・発生数を減らしてください。"));
                }
                bool fromChannel = source?.Spawn.Any(s => s.Enabled && s.Kind == EffectSpawnerKind.FromChannel) ?? false;
                if (part.TotalSpawned == 0)
                {
                    Diagnostics.Add(fromChannel && !hasSceneDepth
                        ? new EffectDiagnostic(EffectDiagnosticSeverity.Info,
                            $"Part '{name}': 粒は生まれませんでした(FromChannel。レベル無しでは深度衝突が起きないので、衝突イベントも出ません)。",
                            Part: id, Hint: "--level を付けると衝突とイベントまで確かめられます。")
                        : EffectDiagnostic.Warning($"Part '{name}': 粒が一度も生まれませんでした。", part: id,
                            hint: "Spawn 欄(Rate / Burst の時刻と周期 / 有効)を確認してください。"));
                }
                if (part.BoundsMin is { } min && part.BoundsMax is { } max && !Inside(min, max, boundsMin, boundsMax))
                {
                    (Vector3 suggestMin, Vector3 suggestMax) = Pad(Union(min, boundsMin, Math.Min), Union(max, boundsMax, Math.Max));
                    Diagnostics.Add(EffectDiagnostic.Warning(
                        $"Part '{name}': 粒が固定 bounds の外へ出ました(実測 {Format(min)}〜{Format(max)}、設定 {Format(boundsMin)}〜{Format(boundsMax)})。", part: id,
                        hint: $"BoundsMin / BoundsMax を {Format(suggestMin)} / {Format(suggestMax)} にしてください(カリングとソートが bounds を使う)。"));
                }
            }
            for (int c = 0; c < Channels.Count; c++)
            {
                EffectSimulatedChannel channel = Channels[c];
                IReadOnlyList<string> channelNames = layout?.ChannelNames ?? asset.Channels.Select(x => x.Name).ToList();
                string name = c < channelNames.Count ? channelNames[c] : $"#{c}";
                if (channel.Overflow > 0)
                {
                    Diagnostics.Add(EffectDiagnostic.Warning(
                        $"Channel '{name}': 容量 {asset.ChannelCapacity} を超えてのべ {channel.Overflow} 件を捨てました。",
                        hint: "ChannelCapacity を上げるか、書く側の条件(hitMinSpeed など)を厳しくしてください。"));
                }
                if (channel.DroppedByGeneration > 0)
                {
                    Diagnostics.Add(new EffectDiagnostic(EffectDiagnosticSeverity.Info,
                        $"Channel '{name}': 連鎖の深さの上限 {asset.MaxGeneration} で {channel.DroppedByGeneration} 件を打ち切りました。"));
                }
            }
        }

        private static int NextCapacity(int maxAlive)
        {
            int capacity = 64;
            while (capacity < maxAlive * 3 / 2)
            {
                capacity *= 2;
            }
            return capacity;
        }

        private static bool Inside(Vector3 min, Vector3 max, Vector3 boxMin, Vector3 boxMax) =>
            min.X >= boxMin.X && min.Y >= boxMin.Y && min.Z >= boxMin.Z
            && max.X <= boxMax.X && max.Y <= boxMax.Y && max.Z <= boxMax.Z;

        private static Vector3 Union(Vector3 a, Vector3 b, Func<float, float, float> pick) =>
            new(pick(a.X, b.X), pick(a.Y, b.Y), pick(a.Z, b.Z));

        private static (Vector3, Vector3) Pad(Vector3 min, Vector3 max)
        {
            Vector3 margin = new((max.X - min.X) * 0.1f, (max.Y - min.Y) * 0.1f, (max.Z - min.Z) * 0.1f);
            return (new Vector3(min.X - margin.X, min.Y - margin.Y, min.Z - margin.Z),
                new Vector3(max.X + margin.X, max.Y + margin.Y, max.Z + margin.Z));
        }

        private static string Format(Vector3 v) =>
            FormattableString.Invariant($"({v.X:0.##}, {v.Y:0.##}, {v.Z:0.##})");

        private sealed class PartAccumulator
        {
            public int Index;
            private int _capacity;
            private int _maxAlive;
            private int _finalAlive;
            private long _spawned;
            private long _nan;
            private int _atCapacity;
            private Vector3? _min;
            private Vector3? _max;

            public void Add(JsonElement part)
            {
                _capacity = part.GetProperty("capacity").GetInt32();
                int alive = part.GetProperty("alive").GetInt32();
                _maxAlive = Math.Max(_maxAlive, alive);
                _finalAlive = alive;
                _spawned += part.GetProperty("spawned").GetInt64();
                _nan += part.GetProperty("nan").GetInt64();
                if (alive >= _capacity || part.GetProperty("dead").GetInt64() == 0)
                {
                    _atCapacity++;
                }
                if (part.GetProperty("boundsMin").ValueKind == JsonValueKind.Array)
                {
                    Vector3 min = ReadVector(part.GetProperty("boundsMin"));
                    Vector3 max = ReadVector(part.GetProperty("boundsMax"));
                    _min = _min is { } m ? Union(m, min, Math.Min) : min;
                    _max = _max is { } n ? Union(n, max, Math.Max) : max;
                }
            }

            public EffectSimulatedPart ToSummary() =>
                new(Index, _capacity, _maxAlive, _finalAlive, _spawned, _nan, _atCapacity, _min, _max);

            private static Vector3 ReadVector(JsonElement e)
            {
                float At(int i) => e[i].ValueKind == JsonValueKind.Number ? e[i].GetSingle() : float.NaN;
                return new Vector3(At(0), At(1), At(2));
            }
        }
    }
}
