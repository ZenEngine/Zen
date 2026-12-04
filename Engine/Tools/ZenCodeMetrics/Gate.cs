using System.Text;
using System.Text.Encodings.Web;
using System.Text.Json;
using System.Text.RegularExpressions;

namespace ZenCodeMetrics;

internal sealed class ToolException(string message) : Exception(message);

internal sealed class RuleConfig
{
    public string Id { get; set; } = "";
    /// <summary>拡張子(".h" など。"*" = すべて)→ 上限。載っていない拡張子にはこの規則を掛けない。</summary>
    public Dictionary<string, int> Limits { get; set; } = [];
    public string Advice { get; set; } = "";
}

internal sealed class OverrideConfig
{
    public List<string> Paths { get; set; } = [];
    public Dictionary<string, int> Limits { get; set; } = [];
    public Dictionary<string, string> Advice { get; set; } = [];
}

internal sealed class GateConfig
{
    public List<string> Roots { get; set; } = [];
    public List<string> Extensions { get; set; } = [".h", ".cpp"];
    public List<string> ExcludeDirNames { get; set; } = [];
    public List<string> ExcludeGlobs { get; set; } = [];
    public string Baseline { get; set; } = "baseline.json";
    /// <summary>globals で数えない型(CVar・コンソールコマンドのような「登録するための定義」。状態ではない)。</summary>
    public List<string> IgnoreGlobalTypes { get; set; } = [];
    public List<RuleConfig> Rules { get; set; } = [];
    public List<OverrideConfig> Overrides { get; set; } = [];
}

internal sealed class BaselineFile
{
    public int Version { get; set; } = 1;
    /// <summary>パス → 規則 ID → 記録した値(上限を超えているが、これ以上増えなければ通す)。</summary>
    public SortedDictionary<string, SortedDictionary<string, int>> Files { get; set; } = new(StringComparer.Ordinal);
}

internal enum FindingKind { New, Grown }

internal sealed record Finding(string Path, int Line, string RuleId, FindingKind Kind, int Value, int Limit, int? Recorded, string Detail, string Advice);

internal sealed class GateResult
{
    public int FileCount;
    public List<Finding> Findings = [];
    /// <summary>上限を超えているが記録の範囲内(通す)。</summary>
    public int Grandfathered;
    /// <summary>記録より減ったもの・記録が要らなくなったもの(update-baseline で引き締められる)。</summary>
    public int Tightenable;
    /// <summary>今の値での「上限超過」の一覧(パス → 規則 → 値)。baseline の更新に使う。</summary>
    public SortedDictionary<string, SortedDictionary<string, int>> Exceeding = new(StringComparer.Ordinal);
}

internal static class Gate
{
    public static readonly string[] RuleIds = ["file-lines", "function-lines", "includes", "globals", "unparsed"];

    private static readonly JsonSerializerOptions ReadOptions = new()
    {
        PropertyNameCaseInsensitive = true,
        ReadCommentHandling = JsonCommentHandling.Skip,
        AllowTrailingCommas = true,
    };

    private static readonly JsonSerializerOptions WriteOptions = new()
    {
        WriteIndented = true,
        PropertyNamingPolicy = JsonNamingPolicy.CamelCase,
        Encoder = JavaScriptEncoder.UnsafeRelaxedJsonEscaping,
    };

    public static GateConfig LoadConfig(string path)
    {
        GateConfig config = ReadJson<GateConfig>(path);
        if (config.Roots.Count == 0) throw new ToolException($"{path}: roots が空です");
        if (config.Rules.Count == 0) throw new ToolException($"{path}: rules が空です");
        foreach (RuleConfig rule in config.Rules)
        {
            if (!RuleIds.Contains(rule.Id)) throw new ToolException($"{path}: 未知の規則 ID `{rule.Id}`");
            if (rule.Limits.Count == 0) throw new ToolException($"{path}: 規則 `{rule.Id}` の limits が空です");
            if (string.IsNullOrWhiteSpace(rule.Advice)) throw new ToolException($"{path}: 規則 `{rule.Id}` の advice が空です(次にすべきことを書く)");
        }
        if (config.Rules.Select(r => r.Id).Distinct().Count() != config.Rules.Count) throw new ToolException($"{path}: 規則 ID が重複しています");
        foreach (OverrideConfig o in config.Overrides)
        {
            if (o.Paths.Count == 0) throw new ToolException($"{path}: overrides の paths が空です");
            foreach (string id in o.Limits.Keys.Concat(o.Advice.Keys))
                if (!RuleIds.Contains(id)) throw new ToolException($"{path}: overrides に未知の規則 ID `{id}`");
        }
        return config;
    }

    public static BaselineFile LoadBaseline(string path)
    {
        if (!File.Exists(path)) return new BaselineFile();
        BaselineFile baseline = ReadJson<BaselineFile>(path);
        foreach ((string file, SortedDictionary<string, int> rules) in baseline.Files)
            foreach (string id in rules.Keys)
                if (!RuleIds.Contains(id)) throw new ToolException($"{path}: `{file}` に未知の規則 ID `{id}`");
        return baseline;
    }

    public static void SaveBaseline(string path, BaselineFile baseline)
    {
        string json = JsonSerializer.Serialize(baseline, WriteOptions).Replace("\r\n", "\n") + "\n";
        File.WriteAllText(path, json, new UTF8Encoding(false));
    }

    private static T ReadJson<T>(string path)
    {
        try
        {
            return JsonSerializer.Deserialize<T>(File.ReadAllText(path, Encoding.UTF8), ReadOptions)
                ?? throw new ToolException($"{path}: 中身が空です");
        }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException or JsonException)
        {
            throw new ToolException($"{path}: 読めません({e.Message})");
        }
    }

    public static List<ScannedFile> Scan(string root, GateConfig config, List<string> errors) =>
        Scanner.Scan(root, config.Roots, config.Extensions, config.ExcludeDirNames,
            config.ExcludeGlobs.Select(Scanner.GlobToRegex).ToList(), errors);

    private readonly record struct Measurement(int Value, int Line, string Detail);

    private static Measurement Measure(string ruleId, FileMetrics m, HashSet<string> ignoreGlobalTypes)
    {
        switch (ruleId)
        {
            case "file-lines":
                return new Measurement(m.Lines, 1, $"{m.Lines} 行");
            case "function-lines":
            {
                FunctionInfo? f = m.LongestFunction;
                return f is null ? new Measurement(0, 1, "") : new Measurement(f.Lines, f.StartLine, $"関数 {f.Name} が {f.Lines} 行");
            }
            case "includes":
                return new Measurement(m.Includes, 1, $"#include が {m.Includes} 本");
            case "globals":
            {
                List<GlobalInfo> globals = m.Globals.Where(g => !g.Type.Any(ignoreGlobalTypes.Contains)).ToList();
                int line = globals.Count == 0 ? 1 : globals[0].Line;
                string names = string.Join(", ", globals.Take(3).Select(g => g.Name)) + (globals.Count > 3 ? " …" : "");
                return new Measurement(globals.Count, line, $"名前空間スコープの書き換えられる変数が {globals.Count} 個({names})");
            }
            case "unparsed":
                return new Measurement(m.Parsed ? 0 : 1, 1, $"波括弧の対応が取れず、関数と変数を計測できません({m.ParseError})");
            default:
                throw new ToolException($"未知の規則 ID `{ruleId}`");
        }
    }

    public static GateResult Evaluate(GateConfig config, BaselineFile baseline, IReadOnlyList<ScannedFile> files)
    {
        var result = new GateResult { FileCount = files.Count };
        var overrides = config.Overrides
            .Select(o => (Config: o, Globs: o.Paths.Select(Scanner.GlobToRegex).ToList()))
            .ToList();
        var seen = new HashSet<string>(StringComparer.Ordinal);
        var ignoreGlobalTypes = new HashSet<string>(config.IgnoreGlobalTypes, StringComparer.Ordinal);

        foreach (ScannedFile file in files)
        {
            seen.Add(file.Path);
            baseline.Files.TryGetValue(file.Path, out SortedDictionary<string, int>? recordedRules);
            var matching = overrides.Where(o => o.Globs.Any(g => g.IsMatch(file.Path))).Select(o => o.Config).ToList();

            foreach (RuleConfig rule in config.Rules)
            {
                int? limit = null;
                if (rule.Limits.TryGetValue(file.Extension, out int byExtension)) limit = byExtension;
                else if (rule.Limits.TryGetValue("*", out int any)) limit = any;
                string advice = rule.Advice;
                foreach (OverrideConfig o in matching)
                {
                    if (limit is not null && o.Limits.TryGetValue(rule.Id, out int overridden)) limit = overridden;
                    if (o.Advice.TryGetValue(rule.Id, out string? text)) advice = text;
                }
                if (limit is not int max) continue;

                Measurement measured = Measure(rule.Id, file.Metrics, ignoreGlobalTypes);
                int? recorded = recordedRules is not null && recordedRules.TryGetValue(rule.Id, out int r) ? r : null;

                if (measured.Value <= max)
                {
                    if (recorded is not null) result.Tightenable++;
                    continue;
                }

                if (!result.Exceeding.TryGetValue(file.Path, out SortedDictionary<string, int>? exceeding))
                    result.Exceeding[file.Path] = exceeding = new SortedDictionary<string, int>(StringComparer.Ordinal);
                exceeding[rule.Id] = measured.Value;

                if (recorded is int allowed && measured.Value <= allowed)
                {
                    result.Grandfathered++;
                    if (measured.Value < allowed) result.Tightenable++;
                    continue;
                }

                result.Findings.Add(new Finding(file.Path, measured.Line, rule.Id,
                    recorded is null ? FindingKind.New : FindingKind.Grown,
                    measured.Value, max, recorded, measured.Detail, advice));
            }
        }

        // 消えたファイルの記録も「引き締められる」に数える。
        result.Tightenable += baseline.Files.Keys.Count(path => !seen.Contains(path));
        return result;
    }

    public static string Format(Finding f)
    {
        string state = f.Kind == FindingKind.New
            ? $"上限 {f.Limit}"
            : $"上限 {f.Limit}、記録 {f.Recorded} から増加";
        return $"{f.Path}:{f.Line}: [{f.RuleId}] {f.Detail}({state})。{f.Advice}";
    }

    /// <summary>
    /// 今の計測値から baseline を作り直す。既定では下げる・消すだけ(増やさない・新規に足さない)。
    /// acceptIncrease = true のときだけ、増えた値・新しい超過を記録する。
    /// </summary>
    public static (BaselineFile Updated, int Lowered, int Removed, int Raised, int Added) Rebaseline(
        BaselineFile old, GateResult current, bool acceptIncrease)
    {
        var updated = new BaselineFile();
        int lowered = 0, removed = 0, raised = 0, added = 0;

        foreach ((string path, SortedDictionary<string, int> rules) in current.Exceeding)
        {
            old.Files.TryGetValue(path, out SortedDictionary<string, int>? oldRules);
            foreach ((string id, int value) in rules)
            {
                int? recorded = oldRules is not null && oldRules.TryGetValue(id, out int r) ? r : null;
                int? next;
                if (recorded is int allowed)
                {
                    if (value < allowed) { next = value; lowered++; }
                    else if (value > allowed && acceptIncrease) { next = value; raised++; }
                    else next = allowed;
                }
                else if (acceptIncrease) { next = value; added++; }
                else next = null;

                if (next is int v)
                {
                    if (!updated.Files.TryGetValue(path, out SortedDictionary<string, int>? target))
                        updated.Files[path] = target = new SortedDictionary<string, int>(StringComparer.Ordinal);
                    target[id] = v;
                }
            }
        }

        foreach ((string path, SortedDictionary<string, int> rules) in old.Files)
            foreach (string id in rules.Keys)
                if (!(updated.Files.TryGetValue(path, out SortedDictionary<string, int>? kept) && kept.ContainsKey(id))) removed++;

        return (updated, lowered, removed, raised, added);
    }
}
