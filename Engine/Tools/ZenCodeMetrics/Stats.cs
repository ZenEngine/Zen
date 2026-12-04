using System.Globalization;

namespace ZenCodeMetrics;

internal sealed record Sample(string Label, long Value);
internal sealed record Bin(long Lo, long? Hi, int Count);

internal sealed record GroupStats(
    string Ext, int Count, long Total, long Min, long Max, string? MaxLabel,
    double Median, double Mean, long P90, long P99, List<Bin> Histogram, List<Sample> Top);

internal sealed record StatReport(string Root, string Metric, string Unit, int Unparsed, List<GroupStats> Groups);

/// <summary>計測値の分布(最大・中央値・ヒストグラム・上位)を拡張子ごとに出す。上限を決めるときの根拠にする。</summary>
internal static class Stats
{
    public static readonly string[] Metrics = ["file-lines", "function-lines", "includes", "globals"];

    public static StatReport Build(string root, string metric, IReadOnlyList<ScannedFile> files,
        IReadOnlyList<string> extensions, IReadOnlyList<int> bins, int top)
    {
        var groups = new List<GroupStats>();
        foreach (string ext in extensions)
        {
            var samples = new List<Sample>();
            foreach (ScannedFile f in files.Where(f => f.Extension.Equals(ext, StringComparison.OrdinalIgnoreCase)))
            {
                switch (metric)
                {
                    case "file-lines": samples.Add(new Sample(f.Path, f.Metrics.Lines)); break;
                    case "includes": samples.Add(new Sample(f.Path, f.Metrics.Includes)); break;
                    case "globals": if (f.Metrics.Parsed) samples.Add(new Sample(f.Path, f.Metrics.Globals.Count)); break;
                    case "function-lines":
                        samples.AddRange(f.Metrics.Functions.Select(fn => new Sample($"{f.Path}:{fn.StartLine} {fn.Name}", fn.Lines)));
                        break;
                    default: throw new ToolException($"未知の計測 `{metric}`");
                }
            }
            groups.Add(Summarize(ext, samples, bins, top));
        }

        string unit = metric switch
        {
            "file-lines" => "ファイルの行数(母数 = ファイル)",
            "function-lines" => "関数の行数(母数 = 関数)",
            "includes" => "#include の本数(母数 = ファイル)",
            _ => "名前空間スコープの書き換えられる変数の数(母数 = ファイル)",
        };
        return new StatReport(root.Replace('\\', '/'), metric, unit, files.Count(f => !f.Metrics.Parsed), groups);
    }

    private static GroupStats Summarize(string ext, List<Sample> samples, IReadOnlyList<int> bins, int top)
    {
        // 値の降順、同じ値ならラベル順(出力を決定的にする)。
        var desc = samples.OrderByDescending(s => s.Value).ThenBy(s => s.Label, StringComparer.Ordinal).ToList();
        int n = desc.Count;
        if (n == 0) return new GroupStats(ext, 0, 0, 0, 0, null, 0, 0, 0, 0, Histogram([], bins), []);

        long[] asc = desc.Select(s => s.Value).Reverse().ToArray();
        long total = asc.Sum();
        double median = n % 2 == 1 ? asc[n / 2] : (asc[n / 2 - 1] + asc[n / 2]) / 2.0;
        return new GroupStats(ext, n, total, asc[0], asc[^1], desc[0].Label, median, (double)total / n,
            Percentile(asc, 90), Percentile(asc, 99), Histogram(asc, bins), desc.Take(top).ToList());
    }

    // nearest-rank 法
    private static long Percentile(long[] asc, int p)
    {
        int rank = (int)Math.Ceiling(p / 100.0 * asc.Length);
        return asc[Math.Clamp(rank, 1, asc.Length) - 1];
    }

    private static List<Bin> Histogram(long[] asc, IReadOnlyList<int> edges)
    {
        var counts = new int[edges.Count + 1];
        foreach (long v in asc)
        {
            int i = 0;
            while (i < edges.Count && v > edges[i]) i++;
            counts[i]++;
        }
        var result = new List<Bin>(counts.Length);
        for (int i = 0; i < counts.Length; i++)
            result.Add(new Bin(i == 0 ? 0 : edges[i - 1] + 1L, i < edges.Count ? edges[i] : null, counts[i]));
        return result;
    }

    public static void Write(TextWriter w, StatReport r)
    {
        const int barWidth = 40;
        w.WriteLine($"root: {r.Root}");
        w.WriteLine($"metric: {r.Metric} = {r.Unit}");
        if (r.Unparsed > 0) w.WriteLine($"計測できなかったファイル(波括弧の対応が取れない): {r.Unparsed}");

        foreach (GroupStats g in r.Groups)
        {
            w.WriteLine();
            w.WriteLine($"== {g.Ext} ==");
            if (g.Count == 0)
            {
                w.WriteLine("  (該当なし)");
                continue;
            }
            w.WriteLine($"  count  : {g.Count}");
            w.WriteLine($"  total  : {g.Total}");
            w.WriteLine($"  max    : {g.Max}  ({g.MaxLabel})");
            w.WriteLine($"  median : {g.Median.ToString("0.#", CultureInfo.InvariantCulture)}");
            w.WriteLine($"  mean   : {g.Mean.ToString("0.0", CultureInfo.InvariantCulture)}");
            w.WriteLine($"  p90    : {g.P90}");
            w.WriteLine($"  p99    : {g.P99}");
            w.WriteLine($"  min    : {g.Min}");
            w.WriteLine("  distribution:");
            var labels = g.Histogram.Select(b => b.Hi is long hi ? $"{b.Lo}-{hi}" : $"{b.Lo}+").ToList();
            int labelWidth = labels.Max(s => s.Length);
            int countWidth = g.Histogram.Max(b => b.Count).ToString(CultureInfo.InvariantCulture).Length;
            int peak = Math.Max(1, g.Histogram.Max(b => b.Count));
            for (int i = 0; i < g.Histogram.Count; i++)
            {
                int c = g.Histogram[i].Count;
                int len = c == 0 ? 0 : Math.Max(1, (int)Math.Round((double)c / peak * barWidth));
                string pct = (100.0 * c / g.Count).ToString("0.0", CultureInfo.InvariantCulture).PadLeft(5);
                w.WriteLine($"    {labels[i].PadLeft(labelWidth)} | {c.ToString(CultureInfo.InvariantCulture).PadLeft(countWidth)} {pct}% {new string('#', len)}");
            }
            if (g.Top.Count > 0)
            {
                w.WriteLine($"  top {g.Top.Count}:");
                int width = g.Top[0].Value.ToString(CultureInfo.InvariantCulture).Length;
                foreach (Sample s in g.Top)
                    w.WriteLine($"    {s.Value.ToString(CultureInfo.InvariantCulture).PadLeft(width)}  {s.Label}");
            }
        }
    }
}
