using System.Text;
using System.Text.RegularExpressions;

namespace ZenShaderBuild;

internal static partial class DependencyScanner
{
    public static IReadOnlyList<string> Scan(string inputPath, string sourceRoot)
    {
        HashSet<string> visited = new(StringComparer.OrdinalIgnoreCase);
        Queue<string> pending = new();
        pending.Enqueue(Path.GetFullPath(inputPath));
        while (pending.Count > 0)
        {
            string current = pending.Dequeue();
            if (!visited.Add(current) || !File.Exists(current))
            {
                continue;
            }

            string currentDir = Path.GetDirectoryName(current) ?? sourceRoot;
            string text = File.ReadAllText(current, Encoding.UTF8);
            foreach (string dependency in EnumerateDependencies(text, currentDir, sourceRoot))
            {
                if (!visited.Contains(dependency))
                {
                    pending.Enqueue(dependency);
                }
            }
        }
        return visited.OrderBy(static path => path, StringComparer.OrdinalIgnoreCase).ToList();
    }

    private static IEnumerable<string> EnumerateDependencies(string text, string currentDir, string sourceRoot)
    {
        foreach (Match match in IncludeRegex().Matches(text).Cast<Match>())
        {
            string path = ResolveCandidate(match.Groups[1].Value, currentDir, sourceRoot);
            if (File.Exists(path))
            {
                yield return path;
            }
        }

        foreach (Match match in ImportRegex().Matches(text).Cast<Match>())
        {
            string modulePath = match.Groups[1].Value.Replace('.', Path.DirectorySeparatorChar) + ".slang";
            string path = ResolveCandidate(modulePath, currentDir, sourceRoot);
            if (File.Exists(path))
            {
                yield return path;
            }
        }
    }

    private static string ResolveCandidate(string relativePath, string currentDir, string sourceRoot)
    {
        string local = Path.GetFullPath(Path.Combine(currentDir, relativePath));
        if (File.Exists(local))
        {
            return local;
        }
        return Path.GetFullPath(Path.Combine(sourceRoot, relativePath));
    }

    [GeneratedRegex("#include\\s+\"([^\"]+)\"")]
    private static partial Regex IncludeRegex();

    // `__exported import X;`(X を再エクスポートする import)も依存として拾う。拾わないと、再エクスポートされたモジュールだけを
    // 変えたときに、それを間接的に使うパスのジョブキーが変わらず [skip] される(古い DXIL と定数ミラーが残る)。
    [GeneratedRegex("^\\s*(?:__exported\\s+)?import\\s+([A-Za-z0-9_.]+)\\s*;", RegexOptions.Multiline)]
    private static partial Regex ImportRegex();
}
