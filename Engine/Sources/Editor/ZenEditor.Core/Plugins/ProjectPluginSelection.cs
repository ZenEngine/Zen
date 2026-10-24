using System;
using System.Collections.Generic;
using System.IO;
using System.Text;

namespace ZenEditor.Core.Plugins
{
    /// <summary>
    /// .znproj の <c>[Plugins]</c> 表へプラグインの選択を書く(Docs/Design/Plugins.md §3。人が選んだ答えをファイルに残す)。
    /// 他の表・キー・コメントはそのまま残す(TOML のモデル経由で書き直すとコメントが消えるので、表の行だけを書き換える)。
    /// </summary>
    public static class ProjectPluginSelection
    {
        public const string TableHeader = "[Plugins]";

        /// <summary><paramref name="plugin"/> = <paramref name="enabled"/> を書く(あれば置き換え、無ければ表の末尾へ。表が無ければ作る)。</summary>
        public static void Set(string projectFile, string plugin, bool enabled)
        {
            string text = File.Exists(projectFile) ? File.ReadAllText(projectFile) : string.Empty;
            File.WriteAllText(projectFile, Apply(text, plugin, enabled), new UTF8Encoding(false));
        }

        public static string Apply(string text, string plugin, bool enabled)
        {
            string newline = text.Contains("\r\n", StringComparison.Ordinal) ? "\r\n" : "\n";
            var lines = new List<string>(text.Length == 0 ? Array.Empty<string>() : text.Replace("\r\n", "\n").Split('\n'));
            if (lines.Count > 0 && lines[^1].Length == 0)
            {
                lines.RemoveAt(lines.Count - 1); // 末尾の改行は最後に付け直す
            }
            string entry = $"{plugin} = {(enabled ? "true" : "false")}";

            int header = lines.FindIndex(static line => line.Trim() == TableHeader);
            if (header < 0)
            {
                if (lines.Count > 0 && lines[^1].Trim().Length > 0)
                {
                    lines.Add(string.Empty);
                }
                lines.Add(TableHeader);
                lines.Add(entry);
                return string.Join(newline, lines) + newline;
            }

            int end = header + 1;
            while (end < lines.Count && !lines[end].TrimStart().StartsWith('['))
            {
                end++;
            }
            int lastEntry = header;
            for (int i = header + 1; i < end; i++)
            {
                string code = StripComment(lines[i]).Trim();
                if (code.Length == 0)
                {
                    continue;
                }
                lastEntry = i;
                int equals = code.IndexOf('=');
                if (equals > 0 && code[..equals].Trim().Trim('"') == plugin)
                {
                    lines[i] = entry;
                    return string.Join(newline, lines) + newline;
                }
            }
            lines.Insert(lastEntry + 1, entry);
            return string.Join(newline, lines) + newline;
        }

        private static string StripComment(string line)
        {
            int hash = line.IndexOf('#');
            return hash >= 0 ? line[..hash] : line;
        }
    }
}
