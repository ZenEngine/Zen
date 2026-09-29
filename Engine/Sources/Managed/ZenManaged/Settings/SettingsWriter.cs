using System.Text;

namespace ZenManaged.Settings;

/// <summary>
/// 設定の木を TOML の文字列にする(Docs/Design/UserSettings.md §2)。書くのは既定値と違う値だけで、既定のままの項目は
/// コメントで値と範囲を示す(全項目を書くと、後の更新で既定値を変えても手元の古い値で固まる)。知らないキー・セクションはそのまま残す。
/// コメントは毎回ここで生成する(ユーザーが書いたコメントは残らない、とファイルの先頭に書く)。
/// </summary>
internal static class SettingsWriter
{
    public static string Write(SettingsTable tree, IReadOnlyList<UserSettingsCodec> codecs, Func<Type, UserSettingsSection> defaultOf)
    {
        // 登録された型のセクションは、既定値だけでも見出しとコメントを出す(ユーザーが何を書けるか分かるように)。
        foreach (UserSettingsCodec codec in codecs)
        {
            _ = tree.GetOrAddTable(codec.Section);
        }
        var codecBySection = codecs.ToDictionary(static c => c.Section, StringComparer.Ordinal);
        var output = new StringBuilder();
        output.Append("# ユーザー設定(Zen)。手で編集してよい。範囲外の値は起動時に丸める。\n");
        output.Append("# 既定のままの項目はコメント(# から始まる行)で示している。行頭の # を外して値を変えると有効になる。\n");
        output.Append("# このファイルのコメントはエンジンが書き直す(自分で書いたコメントは残らない)。\n");

        // 根の直下の値(見出しの前に書く必要がある)。
        bool wroteRootValue = false;
        foreach ((string key, object? value) in tree.Entries)
        {
            if (value is not SettingsTable)
            {
                output.Append(SettingsTable.FormatKey(key)).Append(" = ").Append(SettingsTable.FormatValue(value)).Append('\n');
                wroteRootValue = true;
            }
        }
        if (wroteRootValue)
        {
            output.Append('\n');
        }
        foreach ((string key, object? value) in tree.Entries)
        {
            if (value is SettingsTable table)
            {
                WriteTable(output, key, table, codecBySection, defaultOf);
            }
        }
        return output.ToString();
    }

    private static void WriteTable(
        StringBuilder output, string path, SettingsTable table,
        Dictionary<string, UserSettingsCodec> codecBySection, Func<Type, UserSettingsSection> defaultOf)
    {
        codecBySection.TryGetValue(path, out UserSettingsCodec? codec);
        var plainKeys = table.Entries.Where(e => e.Value is not SettingsTable || IsFieldOf(codec, e.Key)).ToList();
        var subTables = table.Entries.Where(e => e.Value is SettingsTable && !IsFieldOf(codec, e.Key)).ToList();
        bool hasContent = codec != null || plainKeys.Count > 0;
        if (hasContent)
        {
            output.Append('[').Append(string.Join('.', path.Split('.').Select(SettingsTable.FormatKey))).Append("]\n");
            var written = new HashSet<string>(StringComparer.Ordinal);
            if (codec != null)
            {
                // 型の宣言順に、有効な値か既定値のコメントを書く。
                var defaults = new SettingsTable();
                codec.Write(defaults, defaultOf(codec.SectionType), includeDefaults: true);
                foreach (SettingsFieldInfo field in codec.Fields)
                {
                    if (field.Description is { Length: > 0 } description)
                    {
                        foreach (string line in description.Split('\n'))
                        {
                            output.Append("# ").Append(line.Trim()).Append('\n');
                        }
                    }
                    string hint = field.RangeText != null ? $"  (既定。{field.RangeText})" : "  (既定)";
                    if (table.TryGet(field.Name, out object? value))
                    {
                        output.Append(SettingsTable.FormatKey(field.Name)).Append(" = ").Append(SettingsTable.FormatValue(value));
                        if (field.RangeText != null)
                        {
                            output.Append("  # ").Append(field.RangeText);
                        }
                        output.Append('\n');
                    }
                    else if (defaults.TryGet(field.Name, out object? defaultValue))
                    {
                        output.Append("# ").Append(SettingsTable.FormatKey(field.Name)).Append(" = ")
                            .Append(SettingsTable.FormatValue(defaultValue)).Append(hint).Append('\n');
                    }
                    written.Add(field.Name);
                }
            }
            foreach ((string key, object? value) in plainKeys)
            {
                if (written.Contains(key))
                {
                    continue;
                }
                // 知らないキー(新しい版で足された設定など)。消さずに残す。
                output.Append(SettingsTable.FormatKey(key)).Append(" = ").Append(SettingsTable.FormatValue(value)).Append('\n');
            }
            output.Append('\n');
        }
        foreach ((string key, object? value) in subTables)
        {
            WriteTable(output, path + "." + key, (SettingsTable)value!, codecBySection, defaultOf);
        }
    }

    private static bool IsFieldOf(UserSettingsCodec? codec, string key)
        => codec != null && codec.Fields.Any(f => f.Name == key);
}
