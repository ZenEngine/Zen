using System.Text.RegularExpressions;

namespace ZenCodeMetrics;

internal sealed record ScannedFile(string Path, string Extension, FileMetrics Metrics);

/// <summary>ディレクトリを走査して対象ファイルを計測する。パスはルートからの相対(区切りは `/`)。</summary>
internal static class Scanner
{
    public static List<ScannedFile> Scan(
        string root, IEnumerable<string> subRoots, IReadOnlyCollection<string> extensions,
        IReadOnlyCollection<string> excludeDirNames, IReadOnlyCollection<Regex> excludeGlobs, List<string> errors)
    {
        var extensionSet = new HashSet<string>(extensions, StringComparer.OrdinalIgnoreCase);
        var dirNames = new HashSet<string>(excludeDirNames, StringComparer.OrdinalIgnoreCase);
        var files = new List<ScannedFile>();

        foreach (string subRoot in subRoots)
        {
            string start = Path.GetFullPath(Path.Combine(root, subRoot));
            if (!Directory.Exists(start))
            {
                errors.Add($"ディレクトリが見つかりません: {subRoot}");
                continue;
            }

            foreach (string file in EnumerateFiles(start, dirNames, errors))
            {
                string extension = Path.GetExtension(file);
                if (!extensionSet.Contains(extension)) continue;
                string relative = Path.GetRelativePath(root, file).Replace('\\', '/');
                if (excludeGlobs.Any(g => g.IsMatch(relative))) continue;
                try
                {
                    files.Add(new ScannedFile(relative, extension.ToLowerInvariant(), CppAnalyzer.Analyze(File.ReadAllBytes(file))));
                }
                catch (Exception e) when (e is IOException or UnauthorizedAccessException)
                {
                    errors.Add($"{relative}: {e.Message}");
                }
            }
        }

        files.Sort((a, b) => string.CompareOrdinal(a.Path, b.Path));
        return files;
    }

    private static IEnumerable<string> EnumerateFiles(string root, HashSet<string> excludeDirNames, List<string> errors)
    {
        var stack = new Stack<string>();
        stack.Push(root);
        while (stack.Count > 0)
        {
            string dir = stack.Pop();
            FileSystemInfo[] entries;
            try
            {
                entries = new DirectoryInfo(dir).GetFileSystemInfos();
            }
            catch (Exception e) when (e is IOException or UnauthorizedAccessException)
            {
                errors.Add($"{dir}: {e.Message}");
                continue;
            }

            foreach (FileSystemInfo entry in entries)
            {
                if (entry is DirectoryInfo d)
                {
                    // ジャンクション / シンボリックリンクは辿らない(循環と二重計上を防ぐ)。
                    if ((d.Attributes & FileAttributes.ReparsePoint) != 0) continue;
                    if (excludeDirNames.Contains(d.Name)) continue;
                    stack.Push(d.FullName);
                }
                else
                {
                    yield return entry.FullName;
                }
            }
        }
    }

    /// <summary>glob(`**` = 任意の階層、`*` = 区切りを除く任意の並び、`?` = 1 文字)を、パス全体に一致する正規表現にする。</summary>
    public static Regex GlobToRegex(string glob)
    {
        var sb = new System.Text.StringBuilder("^");
        for (int i = 0; i < glob.Length; i++)
        {
            char c = glob[i];
            if (c == '*' && i + 1 < glob.Length && glob[i + 1] == '*')
            {
                if (i + 2 < glob.Length && glob[i + 2] == '/')
                {
                    sb.Append("(?:.*/)?");
                    i += 2;
                }
                else
                {
                    sb.Append(".*");
                    i++;
                }
            }
            else if (c == '*') sb.Append("[^/]*");
            else if (c == '?') sb.Append("[^/]");
            else sb.Append(Regex.Escape(c.ToString()));
        }
        sb.Append('$');
        return new Regex(sb.ToString(), RegexOptions.IgnoreCase | RegexOptions.CultureInvariant);
    }
}
