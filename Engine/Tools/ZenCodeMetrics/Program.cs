using System.Globalization;
using System.Text;
using System.Text.Encodings.Web;
using System.Text.Json;

namespace ZenCodeMetrics;

internal static class Program
{
    private const int ExitOk = 0;
    private const int ExitViolation = 1;
    private const int ExitToolError = 2;

    private const string Usage = """
        zen-codemetrics - C++ ソースの構造の計測と、肥大を止めるゲート(Docs/Design/CodeMetrics.md)

        使い方:
          zen-codemetrics check --root <repo> --config <metrics.json>
              上限を超えたファイルのうち、baseline に無いもの・baseline より増えたものを違反として報告する。
          zen-codemetrics update-baseline --root <repo> --config <metrics.json> [--accept-increase]
              baseline を今の計測値へ引き締める(下げる・消すだけ)。--accept-increase で増加・新規も記録する
              (上限を緩めるのと同じ。ユーザーの承認が要る)。
          zen-codemetrics stat <dir> [--metric <name>] [--ext .h,.cpp] [--exclude <dir名>]... [--bins a,b,c] [--top n] [--json]
              分布(最大・中央値・ヒストグラム・上位)を出す。metric = file-lines(既定)/ function-lines / includes / globals
          zen-codemetrics selftest
              解析とゲートの自己テスト。

        終了コード: 0 = 違反なし、1 = 違反あり、2 = ツールエラー(設定不正・読めないファイル)
        """;

    private static int Main(string[] args)
    {
        Console.OutputEncoding = new UTF8Encoding(false);
        try
        {
            if (args.Length == 0)
            {
                Console.Error.WriteLine(Usage);
                return ExitToolError;
            }
            switch (args[0])
            {
                case "-h" or "--help":
                    Console.WriteLine(Usage);
                    return ExitOk;
                case "check": return Check(new Arguments(args, 1), update: false);
                case "update-baseline": return Check(new Arguments(args, 1), update: true);
                case "stat": return Stat(new Arguments(args, 1));
                case "selftest": return SelfTest.Run() ? ExitOk : ExitViolation;
                default: throw new ToolException($"未知のコマンド: {args[0]}(--help で使い方)");
            }
        }
        catch (ToolException e)
        {
            Console.Error.WriteLine($"[codemetrics] エラー: {e.Message}");
            return ExitToolError;
        }
    }

    private static int Check(Arguments a, bool update)
    {
        string root = Path.GetFullPath(a.Value("--root") ?? throw new ToolException("--root が要ります"));
        string configPath = Path.GetFullPath(a.Value("--config") ?? throw new ToolException("--config が要ります"));
        bool acceptIncrease = a.Flag("--accept-increase");
        a.EnsureConsumed();
        if (acceptIncrease && !update) throw new ToolException("--accept-increase は update-baseline だけで使えます");
        if (!Directory.Exists(root)) throw new ToolException($"ディレクトリが見つかりません: {root}");

        GateConfig config = Gate.LoadConfig(configPath);
        string baselinePath = Path.GetFullPath(Path.Combine(Path.GetDirectoryName(configPath)!, config.Baseline));
        BaselineFile baseline = Gate.LoadBaseline(baselinePath);

        var errors = new List<string>();
        List<ScannedFile> files = Gate.Scan(root, config, errors);
        // 読めないファイル・無いルートを黙って飛ばさない(計測していないのに緑にしない)。
        if (errors.Count > 0) throw new ToolException("走査に失敗しました:\n  " + string.Join("\n  ", errors));
        if (files.Count == 0) throw new ToolException("対象ファイルが 1 つもありません(roots / extensions / excludeGlobs を確認)");

        GateResult result = Gate.Evaluate(config, baseline, files);

        if (update)
        {
            var (updated, lowered, removed, raised, added) = Gate.Rebaseline(baseline, result, acceptIncrease);
            Gate.SaveBaseline(baselinePath, updated);
            Console.WriteLine($"[codemetrics] baseline を更新: 引き下げ {lowered} / 削除 {removed} / 引き上げ {raised} / 追加 {added}({baselinePath})");
            result = Gate.Evaluate(config, updated, files);
        }

        foreach (Finding f in result.Findings) Console.WriteLine(Gate.Format(f));
        Console.WriteLine($"[codemetrics] 対象 {result.FileCount} ファイル / 違反 {result.Findings.Count} 件 / 記録済みの超過 {result.Grandfathered} 件");
        if (!update && result.Tightenable > 0)
            Console.WriteLine($"[codemetrics] 記録より減ったものが {result.Tightenable} 件あります。`update-baseline` で上限を引き締めてください(戻りを防ぐ)。");
        if (result.Findings.Count > 0)
        {
            Console.WriteLine("[codemetrics] 上限を超えるファイル・関数は増やせません。ファイルを分ける・関数を割る・置き場所を変えるで直してください。"
                + "baseline を増やして通すのは上限を緩めるのと同じなので、ユーザーの承認が要ります(AGENTS.md §3)。");
            return ExitViolation;
        }
        return ExitOk;
    }

    private static int Stat(Arguments a)
    {
        string metric = a.Value("--metric") ?? "file-lines";
        if (!Stats.Metrics.Contains(metric)) throw new ToolException($"未知の計測 `{metric}`({string.Join(" / ", Stats.Metrics)})");
        List<string> extensions = (a.Value("--ext") ?? ".h,.cpp")
            .Split(',', StringSplitOptions.RemoveEmptyEntries | StringSplitOptions.TrimEntries)
            .Select(e => e.StartsWith('.') ? e : "." + e).Distinct(StringComparer.OrdinalIgnoreCase).ToList();
        string binsDefault = metric switch
        {
            "file-lines" => "50,100,200,300,500,1000,2000,5000",
            "function-lines" => "5,10,20,40,80,150,300,600",
            "includes" => "5,10,20,30,50,80",
            _ => "0,1,2,4,8,16",
        };
        List<int> bins = (a.Value("--bins") ?? binsDefault)
            .Split(',', StringSplitOptions.RemoveEmptyEntries | StringSplitOptions.TrimEntries)
            .Select(s => ParseInt(s, "--bins")).Distinct().Order().ToList();
        int top = ParseInt(a.Value("--top") ?? "5", "--top");
        List<string> excludes = a.Values("--exclude");
        if (excludes.Count == 0) excludes = [".git"];
        bool json = a.Flag("--json");
        string dir = Path.GetFullPath(a.Positional() ?? throw new ToolException("ディレクトリを指定してください"));
        a.EnsureConsumed();
        if (extensions.Count == 0 || bins.Count == 0) throw new ToolException("--ext / --bins が空です");
        if (!Directory.Exists(dir)) throw new ToolException($"ディレクトリが見つかりません: {dir}");

        var errors = new List<string>();
        List<ScannedFile> files = Scanner.Scan(dir, ["."], extensions, excludes, [], errors);
        foreach (string error in errors) Console.Error.WriteLine($"[codemetrics] 警告: {error}");

        StatReport report = Stats.Build(dir, metric, files, extensions, bins, top);
        if (json)
        {
            Console.WriteLine(JsonSerializer.Serialize(report, new JsonSerializerOptions
            {
                WriteIndented = true,
                PropertyNamingPolicy = JsonNamingPolicy.CamelCase,
                Encoder = JavaScriptEncoder.UnsafeRelaxedJsonEscaping,
            }));
        }
        else
        {
            Stats.Write(Console.Out, report);
        }
        return ExitOk;
    }

    private static int ParseInt(string s, string name) =>
        int.TryParse(s, NumberStyles.None, CultureInfo.InvariantCulture, out int v)
            ? v
            : throw new ToolException($"{name} の値が不正です: {s}");

    /// <summary>引数の読み取り。読まれなかった引数が残っていたらエラーにする(打ち間違いを黙って無視しない)。</summary>
    private sealed class Arguments(string[] args, int start)
    {
        private readonly List<string> _rest = args.Skip(start).ToList();

        public bool Flag(string name) => _rest.Remove(name);

        public string? Value(string name)
        {
            int i = _rest.IndexOf(name);
            if (i < 0) return null;
            if (i + 1 >= _rest.Count) throw new ToolException($"{name} には値が要ります");
            string value = _rest[i + 1];
            _rest.RemoveRange(i, 2);
            return value;
        }

        public List<string> Values(string name)
        {
            var values = new List<string>();
            while (Value(name) is string v) values.Add(v);
            return values;
        }

        public string? Positional()
        {
            int i = _rest.FindIndex(s => !s.StartsWith('-'));
            if (i < 0) return null;
            string value = _rest[i];
            _rest.RemoveAt(i);
            return value;
        }

        public void EnsureConsumed()
        {
            if (_rest.Count > 0) throw new ToolException($"不明な引数: {string.Join(" ", _rest)}");
        }
    }
}
