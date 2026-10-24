using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Diagnostics.Metrics;
using System.Linq;
using ZenEditor.Core.Diagnostics;

namespace ZenEditor.CLI.Bench
{
    /// <summary>
    /// ベンチ 1 回分の計測点の集計(<see cref="ActivityListener"/> + <see cref="MeterListener"/>)。
    /// span は名前ごとに {回数, 合計, 最大}、名前+注目 tag(type / result / cooker / kind / extension)ごとの小計、
    /// UI 文脈スレッドで止まった span の区間(UI 占有時間 = 区間の和集合)を持つ。カウンタは名前+tag ごとの合計。
    /// コールバックは任意のスレッドから来るのでロックで守る。
    /// </summary>
    internal sealed class BenchTelemetryRecorder : IDisposable
    {
        // 小計を取る tag(これ以外の tag は集計しない = 値の種類が爆発しない)。
        private static readonly string[] BreakdownTags = { "type", "result", "cooker", "kind", "extension" };

        private readonly object _lock = new();
        private readonly int _uiThreadId;
        private readonly ActivityListener _activities;
        private readonly MeterListener _meters;
        private readonly Dictionary<string, SpanStats> _spans = new(StringComparer.Ordinal);
        private readonly Dictionary<string, SpanStats> _breakdown = new(StringComparer.Ordinal);
        private readonly Dictionary<string, long> _counters = new(StringComparer.Ordinal);
        private readonly List<(DateTime Start, DateTime End)> _uiIntervals = new();

        // 時系列(任意。`zen bench level-open --timeline <出力パス>` のときだけ集める)。Chrome の trace 形式で書き、
        // Perfetto(ui.perfetto.dev)/ chrome://tracing で開く。待ちの連鎖(何がいつ走り、何を待っているか)を見るため
        // (EditorPerfMeasurement.md §11.2)。
        private readonly List<TimelineEvent>? _timeline;
        private readonly DateTime _origin = DateTime.UtcNow;

        private readonly record struct TimelineEvent(string Name, double StartUs, double DurationUs, int ThreadId, string Args);

        /// <param name="collectTimeline">全 span を時系列でも持つ(<see cref="WriteTimeline"/> で書く)。</param>
        public BenchTelemetryRecorder(int uiThreadId, bool collectTimeline = false)
        {
            _uiThreadId = uiThreadId;
            _timeline = collectTimeline ? new List<TimelineEvent>() : null;
            _activities = new ActivityListener
            {
                // 定数で判定する(EditorTelemetry の静的初期化の途中=ソース生成中にも呼ばれるので、その静的フィールドに触らない)。
                ShouldListenTo = static source => source.Name is EditorTelemetry.LevelSourceName
                    or EditorTelemetry.CookSourceName or EditorTelemetry.SceneSyncSourceName,
                Sample = static (ref ActivityCreationOptions<ActivityContext> _) => ActivitySamplingResult.AllDataAndRecorded,
                ActivityStopped = OnStopped,
            };
            ActivitySource.AddActivityListener(_activities);

            _meters = new MeterListener
            {
                InstrumentPublished = (instrument, listener) =>
                {
                    if (instrument.Meter.Name == EditorTelemetry.MeterName)
                    {
                        listener.EnableMeasurementEvents(instrument);
                    }
                },
            };
            _meters.SetMeasurementEventCallback<long>(OnMeasurement);
            _meters.Start();
        }

        private void OnStopped(Activity activity)
        {
            double ms = activity.Duration.TotalMilliseconds;
            bool onUiThread = Environment.CurrentManagedThreadId == _uiThreadId
                && activity.OperationName != EditorTelemetry.Spans.LevelOpen; // Level.Open は await を含む経過時間
            lock (_lock)
            {
                Add(_spans, activity.OperationName, ms);
                foreach (string tag in BreakdownTags)
                {
                    if (activity.GetTagItem(tag) is { } value)
                    {
                        Add(_breakdown, $"{activity.OperationName}[{tag}={value}]", ms);
                    }
                }
                if (onUiThread)
                {
                    _uiIntervals.Add((activity.StartTimeUtc, activity.StartTimeUtc + activity.Duration));
                }
                if (_timeline != null)
                {
                    string args = string.Join(",", activity.TagObjects.Select(t =>
                        System.Text.Json.JsonSerializer.Serialize(t.Key) + ":" + System.Text.Json.JsonSerializer.Serialize(t.Value?.ToString())));
                    _timeline.Add(new TimelineEvent(activity.OperationName, (activity.StartTimeUtc - _origin).TotalMicroseconds,
                        activity.Duration.TotalMicroseconds, Environment.CurrentManagedThreadId, args));
                }
            }
        }

        private void OnMeasurement(Instrument instrument, long value, ReadOnlySpan<KeyValuePair<string, object?>> tags, object? state)
        {
            string key = instrument.Name;
            foreach (KeyValuePair<string, object?> tag in tags)
            {
                key += $"[{tag.Key}={tag.Value}]";
            }
            lock (_lock)
            {
                _counters[key] = _counters.GetValueOrDefault(key) + value;
                if (tags.Length > 0)
                {
                    _counters[instrument.Name] = _counters.GetValueOrDefault(instrument.Name) + value; // tag 無しの合計も
                }
            }
        }

        private static void Add(Dictionary<string, SpanStats> table, string key, double ms)
        {
            if (!table.TryGetValue(key, out SpanStats? stats))
            {
                stats = new SpanStats();
                table[key] = stats;
            }
            stats.Count++;
            stats.TotalMs += ms;
            stats.MaxMs = Math.Max(stats.MaxMs, ms);
        }

        public BenchTelemetrySnapshot Snapshot()
        {
            lock (_lock)
            {
                return new BenchTelemetrySnapshot(
                    _spans.ToDictionary(p => p.Key, p => p.Value.ToRecord(), StringComparer.Ordinal),
                    _breakdown.ToDictionary(p => p.Key, p => p.Value.ToRecord(), StringComparer.Ordinal),
                    new Dictionary<string, long>(_counters, StringComparer.Ordinal),
                    UnionMs(_uiIntervals));
            }
        }

        /// <summary>時系列を Chrome の trace 形式(JSON)で書く。集めていなければ何もしない(false)。</summary>
        public bool WriteTimeline(string path)
        {
            List<TimelineEvent> events;
            lock (_lock)
            {
                if (_timeline == null)
                {
                    return false;
                }
                events = new List<TimelineEvent>(_timeline);
            }
            var builder = new System.Text.StringBuilder("{\"traceEvents\":[\n");
            for (int i = 0; i < events.Count; i++)
            {
                TimelineEvent e = events[i];
                builder.Append("{\"name\":").Append(System.Text.Json.JsonSerializer.Serialize(e.Name))
                    .Append(",\"ph\":\"X\",\"pid\":1,\"tid\":").Append(e.ThreadId)
                    .Append(",\"ts\":").Append(e.StartUs.ToString("F1", System.Globalization.CultureInfo.InvariantCulture))
                    .Append(",\"dur\":").Append(e.DurationUs.ToString("F1", System.Globalization.CultureInfo.InvariantCulture))
                    .Append(",\"args\":{").Append(e.Args).Append("}}")
                    .Append(i + 1 < events.Count ? ",\n" : "\n");
            }
            builder.Append("]}\n");
            System.IO.File.WriteAllText(path, builder.ToString());
            return true;
        }

        /// <summary>区間の和集合の長さ(親子・重なりを二重に数えない)。</summary>
        internal static double UnionMs(IEnumerable<(DateTime Start, DateTime End)> intervals)
        {
            double total = 0;
            DateTime? currentStart = null;
            DateTime currentEnd = default;
            foreach ((DateTime start, DateTime end) in intervals.OrderBy(i => i.Start))
            {
                if (currentStart == null || start > currentEnd)
                {
                    if (currentStart != null)
                    {
                        total += (currentEnd - currentStart.Value).TotalMilliseconds;
                    }
                    currentStart = start;
                    currentEnd = end;
                }
                else if (end > currentEnd)
                {
                    currentEnd = end;
                }
            }
            if (currentStart != null)
            {
                total += (currentEnd - currentStart.Value).TotalMilliseconds;
            }
            return total;
        }

        public void Dispose()
        {
            _activities.Dispose();
            _meters.Dispose();
        }

        private sealed class SpanStats
        {
            public long Count;
            public double TotalMs;
            public double MaxMs;

            public BenchSpanStats ToRecord() => new(Count, Math.Round(TotalMs, 3), Math.Round(MaxMs, 3));
        }
    }

    internal sealed record BenchSpanStats(long Count, double TotalMs, double MaxMs);

    internal sealed record BenchTelemetrySnapshot(
        IReadOnlyDictionary<string, BenchSpanStats> Spans,
        IReadOnlyDictionary<string, BenchSpanStats> Breakdown,
        IReadOnlyDictionary<string, long> Counters,
        double UiOccupiedMs);
}
