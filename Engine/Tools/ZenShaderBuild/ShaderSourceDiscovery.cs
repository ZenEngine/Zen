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
            string packageName = MakePackageName(root, file);
            for (int i = 0; i < entryPoints.Count; ++i)
            {
                string entryPoint = entryPoints[i];
                result.Add(new ShaderSource
                {
                    InputPath = Path.GetFullPath(file),
                    EntryPoint = entryPoint,
                    OutputName = MakeOutputName(packageName, entryPoint, entryPoints.Count),
                    PackageName = packageName,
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

    /// <summary>
    /// パッケージ名 = ソースルートからの相対パスのドット結合(例: Zen\Sky\Foo.slang → Zen.Sky.Foo)。
    /// モジュール命名(A.B.C)と揃い、別フォルダの同名ファイルとも衝突しない。
    /// C++ 側は ShaderLibrary::GetBytecode(この名前, エントリ名) で引く。
    /// </summary>
    private static string MakePackageName(string sourceRoot, string inputPath)
    {
        string relativePath = Path.GetRelativePath(sourceRoot, inputPath);
        string stem = Path.ChangeExtension(relativePath, null) ?? Path.GetFileNameWithoutExtension(inputPath);
        stem = stem.Replace(Path.DirectorySeparatorChar, '.').Replace(Path.AltDirectorySeparatorChar, '.');
        return ShaderBuildTargetNaming.ToFileStem(stem);
    }

    private static string MakeOutputName(string packageName, string entryPoint, int entryPointCount)
    {
        if (entryPointCount == 1 && string.Equals(entryPoint, "main", StringComparison.Ordinal))
        {
            return packageName;
        }
        return packageName + "." + ShaderBuildTargetNaming.ToFileStem(entryPoint);
    }

    [GeneratedRegex(@"\[\s*shader\s*\(\s*""[^""]+""\s*\)\s*\]\s*(?:[A-Za-z_][A-Za-z0-9_:<>]*\s+)*(?<name>[A-Za-z_][A-Za-z0-9_]*)\s*\(", RegexOptions.Singleline)]
    private static partial Regex ShaderEntryPointRegex();
}
