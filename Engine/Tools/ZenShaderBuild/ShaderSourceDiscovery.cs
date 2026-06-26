using System.Text;
using System.Text.RegularExpressions;

namespace ZenShaderBuild;

internal static partial class ShaderSourceDiscovery
{
    public static IReadOnlyList<ShaderSource> Discover(string sourceDir)
    {
        string root = Path.GetFullPath(sourceDir);
        if (!Directory.Exists(root))
        {
            throw new DirectoryNotFoundException($"Shader source directory was not found: {root}");
        }

        List<ShaderSource> result = [];
        foreach (string file in Directory.EnumerateFiles(root, "*.slang", SearchOption.AllDirectories)
            .OrderBy(static path => path, StringComparer.OrdinalIgnoreCase))
        {
            string text = File.ReadAllText(file, Encoding.UTF8);
            List<string> entryPoints = DiscoverEntryPoints(text).Distinct(StringComparer.Ordinal).ToList();
            for (int i = 0; i < entryPoints.Count; ++i)
            {
                string entryPoint = entryPoints[i];
                result.Add(new ShaderSource
                {
                    InputPath = Path.GetFullPath(file),
                    EntryPoint = entryPoint,
                    OutputName = MakeOutputName(root, file, entryPoint, entryPoints.Count),
                });
            }
        }
        return result;
    }

    private static IEnumerable<string> DiscoverEntryPoints(string text)
    {
        foreach (Match match in ShaderEntryPointRegex().Matches(text).Cast<Match>())
        {
            yield return match.Groups["name"].Value;
        }
    }

    private static string MakeOutputName(string sourceRoot, string inputPath, string entryPoint, int entryPointCount)
    {
        string relativePath = Path.GetRelativePath(sourceRoot, inputPath);
        string stem = Path.ChangeExtension(relativePath, null) ?? Path.GetFileNameWithoutExtension(inputPath);
        string normalizedStem = ShaderBuildTargetNaming.ToFileStem(stem);
        if (entryPointCount == 1 && string.Equals(entryPoint, "main", StringComparison.Ordinal))
        {
            return normalizedStem;
        }
        return normalizedStem + "." + ShaderBuildTargetNaming.ToFileStem(entryPoint);
    }

    [GeneratedRegex(@"\[\s*shader\s*\(\s*""[^""]+""\s*\)\s*\]\s*(?:[A-Za-z_][A-Za-z0-9_:<>]*\s+)*(?<name>[A-Za-z_][A-Za-z0-9_]*)\s*\(", RegexOptions.Singleline)]
    private static partial Regex ShaderEntryPointRegex();
}
