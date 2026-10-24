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
            List<(string Name, int Index)> entryPoints = DiscoverEntryPoints(text)
                .DistinctBy(static entry => entry.Name, StringComparer.Ordinal).ToList();
            string packageName = MakePackageName(root, file);
            string headerStem = MakeHeaderStem(root, file);
            HashSet<int> consumedDirectives = [];
            for (int i = 0; i < entryPoints.Count; ++i)
            {
                string entryPoint = entryPoints[i].Name;
                result.Add(new ShaderSource
                {
                    InputPath = Path.GetFullPath(file),
                    EntryPoint = entryPoint,
                    OutputName = MakeOutputName(packageName, entryPoint, entryPoints.Count),
                    PackageName = packageName,
                    HeaderName = MakeOutputName(headerStem, entryPoint, entryPoints.Count),
                    Optimization = FindOptimizationDirective(text, entryPoints[i].Index, file, consumedDirectives)
                        ?? ShaderBuildDefaults.Optimization,
                });
            }
            // どのエントリにも結び付かなかった指示行は誤り(置き場所の間違い = 黙って既定に戻さない)。
            foreach (Match directive in OptimizationDirectiveNameRegex().Matches(text).Cast<Match>())
            {
                if (!consumedDirectives.Contains(directive.Index))
                {
                    throw new InvalidDataException(
                        $"{file}: zen-shader-optimization must be on the lines directly above an entry point's attributes"
                        + $" ([numthreads] / [shader(...)] ... then the function): {directive.Value.Trim()}");
                }
            }
        }
        return result;
    }

    private static IEnumerable<(string Name, int Index)> DiscoverEntryPoints(string text)
    {
        foreach (Match match in ShaderEntryPointRegex().Matches(text).Cast<Match>())
        {
            yield return (match.Groups["name"].Value, match.Index);
        }
    }

    /// <summary>
    /// エントリの直前の「属性・コメント・空行」の並び(<c>[shader(...)]</c> の上へ遡り、それ以外の行で止まる)にある
    /// <c>// zen-shader-optimization: O1 &lt;理由&gt;</c> を読む。理由は必須(なぜ既定 O3 から外すかを残す)。無ければ null。
    /// 既定を O3 にしている理由と O1 の危険(nonuniform の印が落ちる)は ZenShaderCompilerOptions.h の kDefaultShaderOptimization。
    /// </summary>
    private static string? FindOptimizationDirective(string text, int entryIndex, string file, HashSet<int> consumed)
    {
        int lineEnd = text.LastIndexOf('\n', Math.Max(entryIndex - 1, 0));
        string? found = null;
        while (lineEnd > 0)
        {
            int lineStart = text.LastIndexOf('\n', lineEnd - 1) + 1;
            string line = text[lineStart..lineEnd].Trim();
            lineEnd = lineStart - 1;
            if (line.Length != 0 && !line.StartsWith('[') && !line.StartsWith("//", StringComparison.Ordinal))
            {
                break;
            }
            if (!OptimizationDirectiveNameRegex().IsMatch(line))
            {
                continue;
            }
            // 名前があれば書式を厳密に見る(レベル空欄・不正値・理由なしは誤り。黙って既定 O3 に戻さない)。
            consumed.Add(text.IndexOf("//", lineStart, StringComparison.Ordinal));
            Match match = OptimizationDirectiveRegex().Match(line);
            if (!match.Success)
            {
                throw new InvalidDataException(
                    $"{file}: zen-shader-optimization must be '// zen-shader-optimization: O0..O3 <reason>': {line}");
            }
            string level = match.Groups["level"].Value.ToUpperInvariant();
            if (found is not null && found != level)
            {
                throw new InvalidDataException($"{file}: conflicting zen-shader-optimization directives for one entry point");
            }
            found = level;
        }
        return found;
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

    /// <summary>
    /// 生成ヘッダの相対ステム = ソースと同じフォルダ階層(例: Passes\Grid.slang → "Passes/Grid")。
    /// C++ 側は #include &lt;Passes/Grid.PsGrid.g.h&gt; のようにソース構成と同じパスで参照できる。
    /// </summary>
    private static string MakeHeaderStem(string sourceRoot, string inputPath)
    {
        string relativePath = Path.GetRelativePath(sourceRoot, inputPath);
        string stem = Path.ChangeExtension(relativePath, null) ?? Path.GetFileNameWithoutExtension(inputPath);
        string[] parts = stem.Split(Path.DirectorySeparatorChar, Path.AltDirectorySeparatorChar);
        return string.Join('/', parts.Select(ShaderBuildTargetNaming.ToFileStem));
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

    [GeneratedRegex(@"^//\s*zen-shader-optimization\s*:\s*(?<level>[Oo][0-3])\s+(?<reason>\S.*)$")]
    private static partial Regex OptimizationDirectiveRegex();

    /// <summary>指示行の名前(書式の正否は問わない)。行頭の空白の後の // から。Index = その // の位置。</summary>
    [GeneratedRegex(@"(?<=^[ \t]*)//[ \t]*zen-shader-optimization\b[^\r\n]*", RegexOptions.Multiline)]
    private static partial Regex OptimizationDirectiveNameRegex();
}
