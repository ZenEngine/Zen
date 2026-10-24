using System.Globalization;
using System.Text;
using Tomlyn;
using Tomlyn.Model;

namespace ZenManaged.Settings;

/// <summary>
/// 設定の木(Docs/Design/UserSettings.md §3.1)。TOML の表を順序付きで持つ。値は bool / long / double / string /
/// <see cref="List{T}"/>(配列)/ <see cref="SettingsTable"/>(表・インラインの表)、または TOML の日時などの読んだままの値。
/// これが設定の正本で、設定の型(record)はこの木の見え方。知らないキー・セクションもここに残るので保存で消えない。
/// </summary>
public sealed class SettingsTable
{
    private readonly OrderedDictionary<string, object?> _entries = new(StringComparer.Ordinal);

    public int Count => _entries.Count;

    public IEnumerable<KeyValuePair<string, object?>> Entries => _entries;

    public bool TryGet(string key, out object? value) => _entries.TryGetValue(key, out value);

    public bool Contains(string key) => _entries.ContainsKey(key);

    public void Set(string key, object? value) => _entries[key] = value;

    public bool Remove(string key) => _entries.Remove(key);

    /// <summary>ドットで区切ったパスの表を返す(無ければ作る)。</summary>
    public SettingsTable GetOrAddTable(string dottedPath)
    {
        SettingsTable current = this;
        foreach (string part in dottedPath.Split('.'))
        {
            if (!current._entries.TryGetValue(part, out object? child) || child is not SettingsTable table)
            {
                table = new SettingsTable();
                current._entries[part] = table;
            }
            current = table;
        }
        return current;
    }

    /// <summary>ドットで区切ったパスの表を返す(無ければ null)。</summary>
    public SettingsTable? FindTable(string dottedPath)
    {
        SettingsTable current = this;
        foreach (string part in dottedPath.Split('.'))
        {
            if (!current._entries.TryGetValue(part, out object? child) || child is not SettingsTable table)
            {
                return null;
            }
            current = table;
        }
        return current;
    }

    /// <summary>ドットで区切ったパスの表を取り除く。</summary>
    public void RemoveTable(string dottedPath)
    {
        int dot = dottedPath.LastIndexOf('.');
        SettingsTable? parent = dot < 0 ? this : FindTable(dottedPath[..dot]);
        parent?._entries.Remove(dot < 0 ? dottedPath : dottedPath[(dot + 1)..]);
    }

    public SettingsTable DeepClone()
    {
        var clone = new SettingsTable();
        foreach ((string key, object? value) in _entries)
        {
            clone._entries[key] = CloneValue(value);
        }
        return clone;
    }

    private static object? CloneValue(object? value) => value switch
    {
        SettingsTable table => table.DeepClone(),
        List<object?> list => list.Select(CloneValue).ToList(),
        _ => value,
    };

    // ===== TOML との変換 =====

    /// <summary>TOML の文字列を読む。構文の誤りがあれば null と理由を返す(呼び出し側が退避する)。</summary>
    internal static SettingsTable? Parse(string text, out string? error)
    {
        error = null;
        Tomlyn.Syntax.DocumentSyntax document = Toml.Parse(text);
        if (document.HasErrors)
        {
            error = string.Join("; ", document.Diagnostics.Select(static d => d.ToString()));
            return null;
        }
        TomlTable model;
        try
        {
            model = document.ToModel();
        }
        catch (Exception e)
        {
            error = e.Message;
            return null;
        }
        return FromModel(model);
    }

    private static SettingsTable FromModel(TomlTable model)
    {
        var table = new SettingsTable();
        foreach ((string key, object value) in model)
        {
            table._entries[key] = FromModelValue(value);
        }
        return table;
    }

    private static object? FromModelValue(object value) => value switch
    {
        TomlTable table => FromModel(table),
        TomlTableArray tables => tables.Select(static t => (object?)FromModel(t)).ToList(),
        TomlArray array => array.Select(static v => v == null ? null : FromModelValue(v)).ToList(),
        int i => (long)i,
        float f => (double)f,
        _ => value,
    };

    /// <summary>値 1 つを TOML の表記にする。</summary>
    public static string FormatValue(object? value) => value switch
    {
        null => "\"\"",
        bool b => b ? "true" : "false",
        long l => l.ToString(CultureInfo.InvariantCulture),
        int i => i.ToString(CultureInfo.InvariantCulture),
        double d => FormatDouble(d),
        float f => FormatDouble(f),
        string s => Quote(s),
        List<object?> list => "[" + string.Join(", ", list.Select(FormatValue)) + "]",
        SettingsTable table => "{ " + string.Join(", ", table.Entries.Select(static e => FormatKey(e.Key) + " = " + FormatValue(e.Value))) + " }",
        _ => Convert.ToString(value, CultureInfo.InvariantCulture) ?? "\"\"",
    };

    private static string FormatDouble(double d)
    {
        if (double.IsNaN(d))
        {
            return "nan";
        }
        if (double.IsInfinity(d))
        {
            return d > 0 ? "inf" : "-inf";
        }
        string text = d.ToString("R", CultureInfo.InvariantCulture);
        return text.Contains('.') || text.Contains('E') || text.Contains('e') ? text : text + ".0";
    }

    private static string Quote(string s)
    {
        var builder = new StringBuilder("\"");
        foreach (char c in s)
        {
            switch (c)
            {
                case '\\': builder.Append("\\\\"); break;
                case '"': builder.Append("\\\""); break;
                case '\n': builder.Append("\\n"); break;
                case '\r': builder.Append("\\r"); break;
                case '\t': builder.Append("\\t"); break;
                default:
                    if (c < 0x20)
                    {
                        builder.Append("\\u").Append(((int)c).ToString("x4", CultureInfo.InvariantCulture));
                    }
                    else
                    {
                        builder.Append(c);
                    }
                    break;
            }
        }
        return builder.Append('"').ToString();
    }

    public static string FormatKey(string key)
    {
        foreach (char c in key)
        {
            if (!(char.IsAsciiLetterOrDigit(c) || c == '_' || c == '-'))
            {
                return Quote(key);
            }
        }
        return key.Length == 0 ? "\"\"" : key;
    }
}
