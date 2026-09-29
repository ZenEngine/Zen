using System.Text;
using System.Text.Json;
using ZenManaged.Settings;

namespace ZenManaged;

/// <summary>
/// ユーザー設定の Operations(Docs/Design/UserSettings.md §3.4 の 5)。AI・ツールがファイルを直接編集したり推測で書いたりせずに、
/// 型・範囲・既定値・今の値を読み、<see cref="UserSettings.Set{T}(T)"/> と同じ検証で書けるようにする。
/// <list type="bullet">
///   <item><c>settings.describe</c> — 全セクションの項目(型・範囲・説明・既定値・今の値・値の出どころ)</item>
///   <item><c>settings.get {section?}</c> — 今の値</item>
///   <item><c>settings.set {key: "Section.Key", value}</c> — 1 項目を変える(寛容な読み込みではなく Set と同じ厳格な検証)</item>
///   <item><c>settings.reset {section?}</c> — 既定値へ戻す</item>
/// </list>
/// </summary>
internal static class SettingsOperations
{
    internal static (bool Ok, string Json, string Error) Handle(string name, JsonElement parameters)
    {
        try
        {
            return name switch
            {
                "settings.describe" => (true, Describe(), ""),
                "settings.get" => Get(OptionalString(parameters, "section")),
                "settings.set" => Set(parameters),
                "settings.reset" => Reset(OptionalString(parameters, "section")),
                _ => (false, "{}", "unknown settings operation: " + name),
            };
        }
        catch (Exception e)
        {
            return (false, "{}", e.Message);
        }
    }

    private static string Describe()
    {
        using var stream = new MemoryStream();
        using (var writer = new Utf8JsonWriter(stream))
        {
            writer.WriteStartObject();
            writer.WriteStartArray("sections");
            foreach (UserSettingsCodec codec in UserSettings.Codecs)
            {
                var current = new SettingsTable();
                var defaults = new SettingsTable();
                var stored = new SettingsTable();
                codec.Write(current, UserSettings.GetBoxed(codec.SectionType), includeDefaults: true);
                codec.Write(defaults, UserSettings.DefaultOf(codec.SectionType), includeDefaults: true);
                codec.Write(stored, UserSettings.GetBoxed(codec.SectionType), includeDefaults: false);
                writer.WriteStartObject();
                writer.WriteString("section", codec.Section);
                writer.WriteBoolean("engine", codec.IsEngine);
                writer.WriteStartArray("fields");
                foreach (SettingsFieldInfo field in codec.Fields)
                {
                    writer.WriteStartObject();
                    writer.WriteString("key", codec.Section + "." + field.Name);
                    writer.WriteString("type", field.TypeName);
                    if (field.RangeText != null)
                    {
                        writer.WriteString("range", field.RangeText);
                    }
                    if (field.Description != null)
                    {
                        writer.WriteString("description", field.Description);
                    }
                    writer.WriteString("default", defaults.TryGet(field.Name, out object? d) ? SettingsTable.FormatValue(d) : "");
                    writer.WriteString("value", current.TryGet(field.Name, out object? v) ? SettingsTable.FormatValue(v) : "");
                    writer.WriteString("source", stored.Contains(field.Name) ? "user" : "default");
                    writer.WriteEndObject();
                }
                writer.WriteEndArray();
                writer.WriteEndObject();
            }
            writer.WriteEndArray();
            writer.WriteEndObject();
        }
        return Encoding.UTF8.GetString(stream.ToArray());
    }

    private static (bool, string, string) Get(string? section)
    {
        var output = new StringBuilder("{");
        bool first = true;
        foreach (UserSettingsCodec codec in UserSettings.Codecs)
        {
            if (section != null && codec.Section != section)
            {
                continue;
            }
            var table = new SettingsTable();
            codec.Write(table, UserSettings.GetBoxed(codec.SectionType), includeDefaults: true);
            output.Append(first ? "" : ",").Append(JsonSerializer.Serialize(codec.Section)).Append(':').Append(ToJson(table));
            first = false;
        }
        if (section != null && first)
        {
            return (false, "{}", $"section not found: {section} (see settings.describe)");
        }
        return (true, output.Append('}').ToString(), "");
    }

    private static (bool, string, string) Set(JsonElement parameters)
    {
        string? key = OptionalString(parameters, "key");
        if (key == null || parameters.ValueKind != JsonValueKind.Object || !parameters.TryGetProperty("value", out JsonElement value))
        {
            return (false, "{}", "params.key (\"Section.Key\") and params.value are required");
        }
        int dot = key.LastIndexOf('.');
        string sectionName = dot > 0 ? key[..dot] : "";
        string field = dot > 0 ? key[(dot + 1)..] : key;
        UserSettingsCodec? codec = UserSettings.Codecs.FirstOrDefault(c => c.Section == sectionName);
        if (codec == null || codec.Fields.All(f => f.Name != field))
        {
            return (false, "{}", $"unknown setting: {key} (see settings.describe)");
        }
        // 今の値の全項目を表にし、1 項目だけ置き換えて読み直す。読み直しで丸め・既定値への戻しが起きたら拒否する(Set と同じく厳格)。
        var table = new SettingsTable();
        codec.Write(table, UserSettings.GetBoxed(codec.SectionType), includeDefaults: true);
        table.Set(field, FromJson(value));
        var context = new SettingsReadContext(codec.Section);
        UserSettingsSection candidate = codec.Read(table, context);
        if (context.Warnings.Count > 0)
        {
            return (false, "{}", "rejected: " + string.Join("; ", context.Warnings));
        }
        SetResult result = UserSettings.SetBoxed(codec.SectionType, candidate);
        string json = "{\"outcome\":" + JsonSerializer.Serialize(result.Outcome.ToString())
            + (result.Reason != null ? ",\"reason\":" + JsonSerializer.Serialize(result.Reason) : "") + "}";
        return (result.IsSatisfied, json, result.IsSatisfied ? "" : $"{result.Outcome}: {result.Reason}");
    }

    private static (bool, string, string) Reset(string? section)
    {
        var outcomes = new List<string>();
        foreach (UserSettingsCodec codec in UserSettings.Codecs)
        {
            if (section != null && codec.Section != section)
            {
                continue;
            }
            SetResult result = UserSettings.SetBoxed(codec.SectionType, UserSettings.DefaultOf(codec.SectionType));
            outcomes.Add(JsonSerializer.Serialize(codec.Section) + ":" + JsonSerializer.Serialize(result.Outcome.ToString()));
        }
        if (section != null && outcomes.Count == 0)
        {
            return (false, "{}", $"section not found: {section} (see settings.describe)");
        }
        return (true, "{" + string.Join(",", outcomes) + "}", "");
    }

    // ===== JSON と設定の木の値の変換 =====

    private static object? FromJson(JsonElement element) => element.ValueKind switch
    {
        JsonValueKind.True => true,
        JsonValueKind.False => false,
        JsonValueKind.String => element.GetString(),
        JsonValueKind.Number => element.TryGetInt64(out long l) ? l : element.GetDouble(),
        JsonValueKind.Array => element.EnumerateArray().Select(FromJson).ToList(),
        JsonValueKind.Object => ObjectFromJson(element),
        _ => null,
    };

    private static SettingsTable ObjectFromJson(JsonElement element)
    {
        var table = new SettingsTable();
        foreach (JsonProperty property in element.EnumerateObject())
        {
            table.Set(property.Name, FromJson(property.Value));
        }
        return table;
    }

    private static string ToJson(object? value) => value switch
    {
        null => "null",
        bool b => b ? "true" : "false",
        long or int => Convert.ToString(value, System.Globalization.CultureInfo.InvariantCulture)!,
        double d => double.IsFinite(d) ? d.ToString("R", System.Globalization.CultureInfo.InvariantCulture) : "null",
        string s => JsonSerializer.Serialize(s),
        List<object?> list => "[" + string.Join(",", list.Select(ToJson)) + "]",
        SettingsTable table => "{" + string.Join(",", table.Entries.Select(e => JsonSerializer.Serialize(e.Key) + ":" + ToJson(e.Value))) + "}",
        _ => JsonSerializer.Serialize(Convert.ToString(value, System.Globalization.CultureInfo.InvariantCulture)),
    };

    private static string? OptionalString(JsonElement parameters, string name)
        => parameters.ValueKind == JsonValueKind.Object && parameters.TryGetProperty(name, out JsonElement e) && e.ValueKind == JsonValueKind.String
            ? e.GetString()
            : null;
}
