using System.Diagnostics;
using System.Text;
using System.Text.Json;

namespace ZenShaderBuild;

internal static class ShaderBuildDriver
{
    public static int Build(BuildOptions opts)
    {
        if (string.IsNullOrWhiteSpace(opts.ManifestPath))
        {
            Console.Error.WriteLine("[error] build requires --manifest <path>.");
            return 1;
        }
        if (string.IsNullOrWhiteSpace(opts.GeneratedDir))
        {
            Console.Error.WriteLine("[error] build requires --generated-dir <dir>.");
            return 1;
        }
        if (!File.Exists(opts.ManifestPath))
        {
            Console.Error.WriteLine($"[error] Shader manifest not found: {opts.ManifestPath}");
            return 1;
        }

        string compilerPath = LocateCompiler(opts.CompilerPath);
        if (!File.Exists(compilerPath))
        {
            ReportMissingCompiler(compilerPath, opts.CompilerPath);
            return 1;
        }

        ShaderManifest manifest;
        try
        {
            manifest = ShaderManifestReader.Read(opts.ManifestPath, opts.TargetName);
        }
        catch (Exception ex)
        {
            Console.Error.WriteLine($"[error] Failed to read shader manifest: {ex.Message}");
            return 1;
        }

        string manifestDir = Path.GetDirectoryName(Path.GetFullPath(opts.ManifestPath)) ?? Directory.GetCurrentDirectory();
        string sourceRoot = string.IsNullOrWhiteSpace(opts.SourceRootPath)
            ? manifestDir
            : Path.GetFullPath(opts.SourceRootPath);
        string generatedDir = Path.GetFullPath(opts.GeneratedDir);
        Directory.CreateDirectory(generatedDir);

        string shaderSourceDir = string.IsNullOrWhiteSpace(manifest.SourceDir)
            ? sourceRoot
            : ResolvePath(sourceRoot, manifest.SourceDir);
        IReadOnlyList<ShaderSource> shaderSources;
        try
        {
            shaderSources = ShaderSourceDiscovery.Discover(shaderSourceDir);
        }
        catch (Exception ex)
        {
            Console.Error.WriteLine($"[error] Failed to discover shader sources: {ex.Message}");
            return 1;
        }
        if (shaderSources.Count == 0)
        {
            Console.Error.WriteLine($"[error] No shader entry points were discovered under: {shaderSourceDir}");
            return 1;
        }

        ShaderBuildOutputLayout outputLayout = ShaderBuildOutputLayout.Create(generatedDir, manifest.Target.Name);
        using ShaderBuildLock buildLock = ShaderBuildLock.Acquire(generatedDir, manifest.Target.Name);
        Directory.CreateDirectory(outputLayout.HeaderDir);
        Directory.CreateDirectory(outputLayout.RuntimeDir);
        Directory.CreateDirectory(outputLayout.IntermediateDir);

        string namespaceName = string.IsNullOrWhiteSpace(manifest.CppNamespace)
            ? ShaderBuildDefaults.Namespace
            : manifest.CppNamespace;
        string compilerFingerprint = ShaderBuildHash.FileFingerprint(compilerPath);

        string artifactsIndexPath = Path.Combine(outputLayout.IntermediateDir, "artifacts.json");
        BuildCache cache = BuildCache.Load(Path.Combine(outputLayout.IntermediateDir, ".shaderbuildcache.json"));
        List<ShaderBuildJob> jobs = shaderSources
            .Select(shader => ShaderBuildJob.Create(
                shader,
                outputLayout,
                namespaceName,
                manifest.Target))
            .ToList();
        BuildResultIndex previousResultIndex = LoadBuildResultIndex(artifactsIndexPath);
        if (!RemoveStaleArtifacts(previousResultIndex, jobs, generatedDir, cache))
        {
            return 1;
        }

        BuildResultIndex resultIndex = new()
        {
            Target = manifest.Target.Name,
        };

        int built = 0;
        int skipped = 0;
        foreach (ShaderBuildJob job in jobs)
        {
            IReadOnlyList<string> dependencies = DependencyScanner.Scan(job.InputPath, shaderSourceDir);
            string jobKey;
            try
            {
                jobKey = ShaderBuildHash.ComputeJobKey(job, dependencies, compilerFingerprint);
            }
            catch (Exception ex)
            {
                Console.Error.WriteLine($"[error] Failed to compute shader job key for {job.InputPath}: {ex.Message}");
                return 1;
            }

            CacheEntry? previous = cache.TryGet(job.Id);
            if (previous is not null && previous.JobKey == jobKey && job.OutputsExist())
            {
                Console.WriteLine($"[skip] {Path.GetFileName(job.InputPath)}");
                ++skipped;
            }
            else
            {
                // ソースルートを import 解決の検索パスとして渡す(サブフォルダのエントリが
                // `import A.B.C`(= <root>/A/B/C.slang)を解決できるようにする)。
                List<string> compilerArgs = [.. job.ToCompilerArguments(), "--search-path", shaderSourceDir];
                int exitCode = RunCompiler(compilerArgs, compilerPath);
                if (exitCode != 0)
                {
                    return exitCode;
                }

                cache.Set(job.Id, new CacheEntry
                {
                    JobKey = jobKey,
                    Header = job.HeaderOutputPath,
                    Reflection = job.ReflectionOutputPath,
                    Bytecode = job.BytecodeOutputPath,
                    ShaderBinary = job.ShaderBinaryOutputPath,
                });
                ++built;
            }

            WriteDepsFile(job, jobKey, dependencies, compilerFingerprint);
            resultIndex.Artifacts.Add(BuildArtifact.FromJob(job, jobKey));
        }

        cache.Save();
        JsonFile.Write(artifactsIndexPath, resultIndex);

        // ランタイム消費用パッケージ(.shaderpkg)をソース単位で書き出す。
        // 形式 = エンジンの Archive(ZnFileSystem/Archive.h): メタ(エントリ名)は構造化、bytecode はバルク。
        // C++ 側は LoadArchiveFromFile + ShaderPackage::Serialize で読む。
        WriteShaderPackages(jobs, outputLayout);

        if (!string.IsNullOrWhiteSpace(opts.StampPath))
        {
            string stampPath = Path.GetFullPath(opts.StampPath);
            Directory.CreateDirectory(Path.GetDirectoryName(stampPath) ?? generatedDir);
            File.WriteAllText(
                stampPath,
                $"target={manifest.Target.Name}{Environment.NewLine}shader-count={shaderSources.Count}{Environment.NewLine}built={built}{Environment.NewLine}skipped={skipped}{Environment.NewLine}",
                Encoding.UTF8);
        }

        Console.WriteLine($"[done] Shader build manifest ({manifest.Target.Name}): {built} built, {skipped} skipped.");
        return 0;
    }

    public static int Clean(CleanOptions opts)
    {
        if (string.IsNullOrWhiteSpace(opts.ManifestPath))
        {
            Console.Error.WriteLine("[error] clean requires --manifest <path>.");
            return 1;
        }
        if (string.IsNullOrWhiteSpace(opts.GeneratedDir))
        {
            Console.Error.WriteLine("[error] clean requires --generated-dir <dir>.");
            return 1;
        }
        if (!File.Exists(opts.ManifestPath))
        {
            Console.Error.WriteLine($"[error] Shader manifest not found: {opts.ManifestPath}");
            return 1;
        }

        ShaderManifest manifest;
        try
        {
            manifest = ShaderManifestReader.Read(opts.ManifestPath, opts.TargetName);
        }
        catch (Exception ex)
        {
            Console.Error.WriteLine($"[error] Failed to read shader manifest: {ex.Message}");
            return 1;
        }

        string generatedDir = Path.GetFullPath(opts.GeneratedDir);
        ShaderBuildOutputLayout outputLayout = ShaderBuildOutputLayout.Create(generatedDir, manifest.Target.Name);
        using ShaderBuildLock buildLock = ShaderBuildLock.Acquire(generatedDir, manifest.Target.Name);
        if (!CleanTargetDirectory(Path.Combine(generatedDir, "include", "targets"), "include", outputLayout.HeaderDir)
            || !CleanTargetDirectory(Path.Combine(generatedDir, "runtime", "targets"), "runtime", outputLayout.RuntimeDir)
            || !CleanTargetDirectory(Path.Combine(generatedDir, "obj", "targets"), "obj", outputLayout.IntermediateDir)
            || !CleanTargetDirectory(Path.Combine(generatedDir, "targets"), "legacy", outputLayout.LegacyTargetDir))
        {
            return 1;
        }
        CleanLegacyRootArtifacts(generatedDir);

        if (!string.IsNullOrWhiteSpace(opts.StampPath))
        {
            string stampPath = Path.GetFullPath(opts.StampPath);
            if (File.Exists(stampPath))
            {
                File.Delete(stampPath);
                Console.WriteLine($"[clean] Removed {stampPath}");
            }
        }

        Console.WriteLine($"[done] Cleaned shader build target ({manifest.Target.Name}).");
        return 0;
    }

    public static int ListShaders(ListShadersOptions opts)
    {
        if (string.IsNullOrWhiteSpace(opts.ManifestPath))
        {
            Console.Error.WriteLine("[error] list-shaders requires --manifest <path>.");
            return 1;
        }
        if (!File.Exists(opts.ManifestPath))
        {
            Console.Error.WriteLine($"[error] Shader manifest not found: {opts.ManifestPath}");
            return 1;
        }

        ShaderManifest manifest;
        try
        {
            manifest = ShaderManifestReader.Read(opts.ManifestPath, opts.TargetName);
        }
        catch (Exception ex)
        {
            Console.Error.WriteLine($"[error] Failed to read shader manifest: {ex.Message}");
            return 1;
        }

        string manifestDir = Path.GetDirectoryName(Path.GetFullPath(opts.ManifestPath)) ?? Directory.GetCurrentDirectory();
        string sourceRoot = string.IsNullOrWhiteSpace(opts.SourceRootPath)
            ? manifestDir
            : Path.GetFullPath(opts.SourceRootPath);
        string shaderSourceDir = string.IsNullOrWhiteSpace(manifest.SourceDir)
            ? sourceRoot
            : ResolvePath(sourceRoot, manifest.SourceDir);

        IReadOnlyList<ShaderSource> shaderSources;
        try
        {
            shaderSources = ShaderSourceDiscovery.Discover(shaderSourceDir);
        }
        catch (Exception ex)
        {
            Console.Error.WriteLine($"[error] Failed to discover shader sources: {ex.Message}");
            return 1;
        }

        Console.WriteLine($"target: {manifest.Target.Name}");
        Console.WriteLine($"sourceDir: {shaderSourceDir}");
        Console.WriteLine($"shaders: {shaderSources.Count}");
        foreach (ShaderSource shader in shaderSources)
        {
            string relativePath = Path.GetRelativePath(shaderSourceDir, shader.InputPath);
            Console.WriteLine($"{relativePath} | entry={shader.EntryPoint} | output={shader.OutputName}");
        }
        return 0;
    }

    private static string LocateCompiler(string? explicitPath)
    {
        if (!string.IsNullOrWhiteSpace(explicitPath))
        {
            return Path.GetFullPath(explicitPath);
        }

        string? env = Environment.GetEnvironmentVariable("ZEN_SHADER_COMPILER");
        if (!string.IsNullOrWhiteSpace(env))
        {
            return Path.GetFullPath(env);
        }

        string baseDir = AppContext.BaseDirectory;
        return Path.Combine(baseDir, "Zen-ShaderCompiler.exe");
    }

    private static void ReportMissingCompiler(string compilerPath, string? explicitPath)
    {
        Console.Error.WriteLine("[error] Zen-ShaderCompiler.exe was not found.");
        Console.Error.WriteLine($"        expected: {Path.GetFullPath(compilerPath)}");

        if (!string.IsNullOrWhiteSpace(explicitPath))
        {
            Console.Error.WriteLine("        lookup: --compiler argument");
        }
        else if (!string.IsNullOrWhiteSpace(Environment.GetEnvironmentVariable("ZEN_SHADER_COMPILER")))
        {
            Console.Error.WriteLine("        lookup: ZEN_SHADER_COMPILER environment variable");
        }
        else
        {
            Console.Error.WriteLine($"        lookup: next to Zen-ShaderBuild.exe ({AppContext.BaseDirectory})");
        }

        Console.Error.WriteLine("        Build host tools first from the repository root:");
        Console.Error.WriteLine("          .\\GenerateProjectFiles.bat");
        Console.Error.WriteLine("          .\\Build.bat ZenTools");
        Console.Error.WriteLine("        Or pass --compiler <path> / set ZEN_SHADER_COMPILER to a valid executable.");
    }

    private static int RunCompiler(IReadOnlyList<string> args, string compilerPath)
    {
        if (!File.Exists(compilerPath))
        {
            ReportMissingCompiler(compilerPath, null);
            return 1;
        }

        ProcessStartInfo startInfo = new()
        {
            FileName = compilerPath,
            UseShellExecute = false,
        };
        foreach (string arg in args)
        {
            startInfo.ArgumentList.Add(arg);
        }

        using Process process = Process.Start(startInfo)
            ?? throw new InvalidOperationException($"Failed to start {compilerPath}.");
        process.WaitForExit();
        return process.ExitCode;
    }

    private static string ResolvePath(string root, string path)
    {
        return Path.IsPathRooted(path) ? Path.GetFullPath(path) : Path.GetFullPath(Path.Combine(root, path));
    }

    private static bool IsWithinDirectory(string parentDir, string path)
    {
        string parent = Path.GetFullPath(parentDir).TrimEnd(Path.DirectorySeparatorChar, Path.AltDirectorySeparatorChar)
            + Path.DirectorySeparatorChar;
        string child = Path.GetFullPath(path).TrimEnd(Path.DirectorySeparatorChar, Path.AltDirectorySeparatorChar)
            + Path.DirectorySeparatorChar;
        return child.StartsWith(parent, StringComparison.OrdinalIgnoreCase);
    }

    private static bool CleanTargetDirectory(string allowedRoot, string label, string targetDir)
    {
        if (!IsWithinDirectory(allowedRoot, targetDir))
        {
            Console.Error.WriteLine($"[error] Refusing to clean outside generated {label} targets directory: {targetDir}");
            return false;
        }

        if (Directory.Exists(targetDir))
        {
            Directory.Delete(targetDir, recursive: true);
            Console.WriteLine($"[clean] Removed {targetDir}");
        }

        return true;
    }

    private static BuildResultIndex LoadBuildResultIndex(string path)
    {
        if (!File.Exists(path))
        {
            return new BuildResultIndex();
        }

        try
        {
            BuildResultIndex? result = JsonSerializer.Deserialize<BuildResultIndex>(File.ReadAllText(path));
            return result ?? new BuildResultIndex();
        }
        catch
        {
            return new BuildResultIndex();
        }
    }

    private static bool RemoveStaleArtifacts(
        BuildResultIndex previousResultIndex,
        IReadOnlyList<ShaderBuildJob> currentJobs,
        string generatedDir,
        BuildCache cache)
    {
        HashSet<string> currentJobIds = currentJobs
            .Select(static job => job.Id)
            .ToHashSet(StringComparer.OrdinalIgnoreCase);
        cache.RemoveExcept(currentJobIds);

        HashSet<string> currentOutputPaths = currentJobs
            .SelectMany(static job => EnumerateJobOutputPaths(job))
            .Select(NormalizePath)
            .ToHashSet(StringComparer.OrdinalIgnoreCase);

        HashSet<string> stalePaths = new(StringComparer.OrdinalIgnoreCase);
        foreach (BuildArtifact artifact in previousResultIndex.Artifacts)
        {
            foreach (string path in EnumerateArtifactOutputPaths(artifact))
            {
                if (string.IsNullOrWhiteSpace(path))
                {
                    continue;
                }

                string fullPath = NormalizePath(path);
                if (currentOutputPaths.Contains(fullPath))
                {
                    continue;
                }
                stalePaths.Add(fullPath);
            }
        }

        int removedCount = 0;
        foreach (string path in stalePaths.OrderBy(static value => value, StringComparer.OrdinalIgnoreCase))
        {
            if (!TryRemoveGeneratedFile(generatedDir, path, out bool removed))
            {
                return false;
            }
            if (removed)
            {
                ++removedCount;
            }
        }

        if (removedCount > 0)
        {
            Console.WriteLine($"[stale] Removed {removedCount} obsolete shader artifacts.");
        }
        return true;
    }

    private static IEnumerable<string> EnumerateJobOutputPaths(ShaderBuildJob job)
    {
        yield return job.HeaderOutputPath;
        yield return job.ReflectionOutputPath;
        yield return job.BytecodeOutputPath;
        yield return job.ShaderBinaryOutputPath;
        yield return job.DepsOutputPath;
    }

    private static IEnumerable<string> EnumerateArtifactOutputPaths(BuildArtifact artifact)
    {
        yield return artifact.Header;
        yield return artifact.Reflection;
        yield return artifact.Bytecode;
        yield return artifact.ShaderBinary;
        if (!string.IsNullOrWhiteSpace(artifact.Deps))
        {
            yield return artifact.Deps;
        }
        else if (TryInferDepsPath(artifact, out string depsPath))
        {
            yield return depsPath;
        }
    }

    private static bool TryInferDepsPath(BuildArtifact artifact, out string depsPath)
    {
        depsPath = "";
        if (!string.IsNullOrWhiteSpace(artifact.Bytecode))
        {
            depsPath = Path.Combine(
                Path.GetDirectoryName(artifact.Bytecode) ?? "",
                Path.GetFileNameWithoutExtension(artifact.Bytecode) + ".deps.json");
            return true;
        }

        const string reflectionSuffix = ".shader.json";
        if (!string.IsNullOrWhiteSpace(artifact.Reflection)
            && artifact.Reflection.EndsWith(reflectionSuffix, StringComparison.OrdinalIgnoreCase))
        {
            depsPath = artifact.Reflection[..^reflectionSuffix.Length] + ".deps.json";
            return true;
        }

        return false;
    }

    private static bool TryRemoveGeneratedFile(string generatedDir, string path, out bool removed)
    {
        removed = false;
        if (string.IsNullOrWhiteSpace(path))
        {
            return true;
        }

        string fullPath = NormalizePath(path);
        if (!IsWithinDirectory(generatedDir, fullPath))
        {
            Console.Error.WriteLine($"[error] Refusing to remove stale shader artifact outside generated directory: {fullPath}");
            return false;
        }

        if (!File.Exists(fullPath))
        {
            return true;
        }

        File.Delete(fullPath);
        removed = true;
        Console.WriteLine($"[stale] Removed {fullPath}");
        return true;
    }

    private static string NormalizePath(string path)
    {
        return Path.GetFullPath(path);
    }

    private static void CleanLegacyRootArtifacts(string generatedDir)
    {
        if (!Directory.Exists(generatedDir))
        {
            return;
        }

        string[] legacyPatterns =
        [
            "*.g.h",
            "*.layout.g.h",
            "*.generated.h",
            "*.shader.json",
            "*.dxil",
            "*.hlsl",
            "*.shaderbin",
            "*.deps.json",
            ".shaderbuildcache.json",
            "artifacts.json",
        ];

        foreach (string pattern in legacyPatterns)
        {
            foreach (string file in Directory.EnumerateFiles(generatedDir, pattern, SearchOption.TopDirectoryOnly))
            {
                File.Delete(file);
                Console.WriteLine($"[clean] Removed {file}");
            }
        }

        string legacyCommonDir = Path.Combine(generatedDir, "common");
        if (Directory.Exists(legacyCommonDir))
        {
            Directory.Delete(legacyCommonDir, recursive: true);
            Console.WriteLine($"[clean] Removed {legacyCommonDir}");
        }

        DeleteEmptyDirectory(Path.Combine(generatedDir, "targets"));
    }

    private static void DeleteEmptyDirectory(string path)
    {
        if (!Directory.Exists(path) || Directory.EnumerateFileSystemEntries(path).Any())
        {
            return;
        }

        Directory.Delete(path);
        Console.WriteLine($"[clean] Removed {path}");
    }

    // エンジン Archive(ZnFileSystem/Archive.h)互換のバイナリ。ヘッダ = magic "ZNBA"(0x41424E5A) + version。
    // 以降 payload: vector<ShaderEntry> = u32 count, 各 { String name(u32 len + utf8), vector<byte> bytecode(u32 count + bytes) }。
    private const uint ArchiveMagic = 0x41424E5Au;
    private const uint ShaderPackageVersion = 1u;

    private static void WriteShaderPackages(IReadOnlyList<ShaderBuildJob> jobs, ShaderBuildOutputLayout outputLayout)
    {
        // パッケージ名 = 相対パスのドット結合(PackageName)。ファイル名単位だと別フォルダの
        // 同名ファイルが 1 つの .shaderpkg に混ざってしまうため、フルパス由来の名前で分ける。
        foreach (IGrouping<string, ShaderBuildJob> group in jobs.GroupBy(
            job => job.PackageName, StringComparer.Ordinal))
        {
            string packagePath = Path.Combine(outputLayout.RuntimeDir, group.Key + ".shaderpkg");

            using MemoryStream stream = new();
            using BinaryWriter writer = new(stream); // 既定で little-endian。
            writer.Write(ArchiveMagic);
            writer.Write(ShaderPackageVersion);

            List<ShaderBuildJob> entries = group.ToList();
            writer.Write((uint)entries.Count);
            foreach (ShaderBuildJob job in entries)
            {
                byte[] nameBytes = Encoding.UTF8.GetBytes(job.EntryPoint);
                writer.Write((uint)nameBytes.Length);
                writer.Write(nameBytes);

                byte[] bytecode = File.Exists(job.BytecodeOutputPath)
                    ? File.ReadAllBytes(job.BytecodeOutputPath)
                    : [];
                writer.Write((uint)bytecode.Length);
                writer.Write(bytecode);
            }

            writer.Flush();
            File.WriteAllBytes(packagePath, stream.ToArray());
            Console.WriteLine($"[done] Packaged {packagePath}");
        }
    }

    private static void WriteDepsFile(
        ShaderBuildJob job,
        string jobKey,
        IReadOnlyList<string> dependencies,
        string compilerFingerprint)
    {
        ShaderDeps deps = new()
        {
            JobKey = jobKey,
            Source = job.InputPath,
            Compiler = compilerFingerprint,
            EntryPoint = job.EntryPoint,
            Profile = job.Profile,
            Format = job.Format,
            Target = job.TargetName,
            Namespace = job.NamespaceName,
            TargetNamespace = job.TargetNamespaceName,
            Defines = job.Defines.ToList(),
            Dependencies = dependencies.ToList(),
        };
        JsonFile.Write(job.DepsOutputPath, deps);
    }
}
