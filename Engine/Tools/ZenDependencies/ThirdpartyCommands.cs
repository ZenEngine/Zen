using System.Diagnostics;
using System.CommandLine;

namespace ZenDependencies
{
    internal enum ThirdpartyPlatform
    {
        Win64
    }

    internal enum ThirdpartyConfiguration
    {
        Debug,
        Development,
        Retail,
        All
    }

    internal sealed class ThirdpartyOptions
    {
        public ThirdpartyPlatform Platform { get; init; } = ThirdpartyPlatform.Win64;
        public ThirdpartyConfiguration Configuration { get; init; } = ThirdpartyConfiguration.All;
        public string[] Dependencies { get; init; } = ["All"];
        public bool CheckOnly { get; init; }
    }

    internal static class ThirdpartyCommands
    {
        public static Command Create()
        {
            var platformOption = new Option<ThirdpartyPlatform>("--platform")
            {
                DefaultValueFactory = _ => ThirdpartyPlatform.Win64
            };

            var configurationOption = new Option<ThirdpartyConfiguration>("--configuration")
            {
                DefaultValueFactory = _ => ThirdpartyConfiguration.All
            };

            var dependencyOption = new Option<string[]>("--dependency")
            {
                AllowMultipleArgumentsPerToken = true,
                DefaultValueFactory = _ => ["All"]
            };

            var checkOnlyOption = new Option<bool>("--checkonly")
            {
                DefaultValueFactory = _ => false
            };

            var thirdpartyCommand = new Command("thirdparty", "Build or validate thirdparty dependencies")
            {
                platformOption,
                configurationOption,
                dependencyOption,
                checkOnlyOption
            };

            thirdpartyCommand.SetAction(parseResult =>
            {
                var options = new ThirdpartyOptions
                {
                    Platform = parseResult.GetValue(platformOption),
                    Configuration = parseResult.GetValue(configurationOption),
                    Dependencies = NormalizeDependencies(parseResult.GetValue(dependencyOption) ?? ["All"]),
                    CheckOnly = parseResult.GetValue(checkOnlyOption)
                };

                return Run(options);
            });

            return thirdpartyCommand;
        }

        private static string[] NormalizeDependencies(string[] dependencies)
        {
            return dependencies
                .SelectMany(d => d.Split(',', StringSplitOptions.TrimEntries | StringSplitOptions.RemoveEmptyEntries))
                .DefaultIfEmpty("All")
                .ToArray();
        }

        private static int Run(ThirdpartyOptions options)
        {
            string repoRoot = FindRepoRoot(Environment.CurrentDirectory, AppContext.BaseDirectory);
            string thirdpartyRoot = Path.Combine(repoRoot, "Engine", "Thirdparty");
            bool explicitDependencySelection = options.Dependencies.Length > 0 &&
                !options.Dependencies.Any(d => string.Equals(d, "All", StringComparison.OrdinalIgnoreCase));

            Console.WriteLine("Zen Thirdparty Build");
            Console.WriteLine($"  Root          : {repoRoot}");
            Console.WriteLine($"  Platform      : {options.Platform}");
            Console.WriteLine($"  Configuration : {options.Configuration}");
            Console.WriteLine($"  Mode          : {(options.CheckOnly ? "CheckOnly" : "Build")}");

            bool allOk = true;
            foreach (string dependency in GetSelectedDependencies(options.Dependencies))
            {
                allOk = CheckDependency(dependency, thirdpartyRoot, explicitDependencySelection, options) && allOk;
            }

            if (!allOk)
            {
                Console.WriteLine();
                WriteError("Thirdparty check failed.");
                return 1;
            }

            Console.WriteLine();
            Console.WriteLine("Thirdparty dependencies are ready.");
            return 0;
        }

        private static string FindRepoRoot(params string[] startDirectories)
        {
            foreach (string startDirectory in startDirectories)
            {
                DirectoryInfo? directory = new(startDirectory);
                while (directory != null)
                {
                    if (File.Exists(Path.Combine(directory.FullName, "ZenDeps.json")) &&
                        Directory.Exists(Path.Combine(directory.FullName, "Engine")))
                    {
                        return directory.FullName;
                    }

                    directory = directory.Parent;
                }
            }

            throw new InvalidOperationException("Could not locate Zen repository root.");
        }

        private static IEnumerable<string> GetSelectedDependencies(string[] dependencies)
        {
            if (dependencies.Length == 0 || dependencies.Any(d => string.Equals(d, "All", StringComparison.OrdinalIgnoreCase)))
            {
                return ["bc7enc_rdo", "Nvtt", "GameInput", "DirectStorage", "Pix"];
            }

            return dependencies;
        }

        private static bool CheckDependency(string dependency, string thirdpartyRoot, bool explicitDependencySelection, ThirdpartyOptions options)
        {
            return dependency.ToLowerInvariant() switch
            {
                "bc7enc_rdo" => CheckBc7EncRdo(thirdpartyRoot, options),
                "nvtt" => CheckNvtt(thirdpartyRoot, explicitDependencySelection, options),
                "gameinput" => CheckInstalledDependency("GameInput", Path.Combine(thirdpartyRoot, "Windows", "GameInput"), explicitDependencySelection,
                    [
                        "LICENSE.txt",
                        Path.Combine("native", "include", "GameInput.h"),
                        Path.Combine("native", "lib", "x64", "GameInput.lib")
                    ]),
                "directstorage" => CheckInstalledDependency("DirectStorage", Path.Combine(thirdpartyRoot, "Windows", "DirectStorage"), explicitDependencySelection,
                    [
                        "README.md",
                        "NOTICES.txt",
                        Path.Combine("native", "lib", "x64", "dstorage.lib"),
                        Path.Combine("native", "winmd", "Microsoft.Direct3D.DirectStorage.winmd")
                    ]),
                "pix" => CheckInstalledDependency("Pix", Path.Combine(thirdpartyRoot, "Windows", "Pix"), explicitDependencySelection,
                    [
                        Path.Combine("Include", "WinPixEventRuntime", "pix3.h"),
                        Path.Combine("bin", "x64", "WinPixEventRuntime.lib"),
                        Path.Combine("bin", "x64", "WinPixEventRuntime.dll")
                    ]),
                _ => UnknownDependency(dependency)
            };
        }

        private static bool CheckBc7EncRdo(string thirdpartyRoot, ThirdpartyOptions options)
        {
            string root = Path.Combine(thirdpartyRoot, "bc7enc_rdo");
            bool ok = true;

            WriteStep("Checking bc7enc_rdo");
            ok = TestRequiredPath(Path.Combine(root, "Include", "bc7enc.h"), "bc7enc_rdo public header") && ok;
            ok = TestRequiredPath(Path.Combine(root, "Include", "rdo_bc_encoder.h"), "bc7enc_rdo RDO header") && ok;
            ok = TestRequiredPath(Path.Combine(root, "Lib", "Windows", "bc7enc.lib"), "bc7enc_rdo Win64 import/static library") && ok;
            ok = TestRequiredPath(Path.Combine(root, "LICENSE"), "bc7enc_rdo license") && ok;
            ok = InvokeDependencyTool("bc7enc_rdo", root, options) && ok;

            return ok;
        }

        private static bool CheckNvtt(string thirdpartyRoot, bool explicitDependencySelection, ThirdpartyOptions options)
        {
            string root = Path.Combine(thirdpartyRoot, "Nvtt");

            if (!Directory.Exists(root))
            {
                WriteStep("Checking Nvtt");
                if (explicitDependencySelection)
                {
                    WriteMissing($"Nvtt is not installed ({root})");
                    return false;
                }

                Console.WriteLine("  SKIP Nvtt is not installed");
                return true;
            }

            bool ok = true;
            WriteStep("Checking Nvtt");
            ok = TestRequiredPath(Path.Combine(root, "include", "nvtt", "nvtt.h"), "NVTT public header") && ok;
            ok = TestRequiredPath(Path.Combine(root, "lib", "x64-v142", "nvtt30204.lib"), "NVTT Win64 import library") && ok;
            ok = TestRequiredPath(Path.Combine(root, "nvtt30204.dll"), "NVTT runtime DLL") && ok;
            ok = TestRequiredPath(Path.Combine(root, "license_information.txt"), "NVTT license information") && ok;
            ok = InvokeDependencyTool("Nvtt", root, options) && ok;

            if (ok)
            {
                Console.WriteLine("  NOTE NVTT is treated as a tool-only dependency until its redistribution terms are explicitly confirmed.");
            }

            return ok;
        }

        private static bool CheckInstalledDependency(string name, string root, bool explicitDependencySelection, IReadOnlyList<string> requiredPaths)
        {
            if (!Directory.Exists(root))
            {
                WriteStep($"Checking {name}");
                if (explicitDependencySelection)
                {
                    WriteMissing($"{name} is not installed ({root})");
                    return false;
                }

                Console.WriteLine($"  SKIP {name} is not installed");
                return true;
            }

            bool ok = true;
            WriteStep($"Checking {name}");
            foreach (string relativePath in requiredPaths)
            {
                ok = TestRequiredPath(Path.Combine(root, relativePath), $"{name} {relativePath}") && ok;
            }

            return ok;
        }

        private static bool InvokeDependencyTool(string name, string root, ThirdpartyOptions options)
        {
            string toolPath = Path.Combine(root, OperatingSystem.IsWindows() ? "ZenBuildThirdparty.exe" : "ZenBuildThirdparty");
            if (!File.Exists(toolPath))
            {
                return true;
            }

            if (options.CheckOnly)
            {
                WriteOk($"{name} has custom build tool");
                return true;
            }

            WriteStep($"Building {name}");
            using Process process = new();
            process.StartInfo.FileName = toolPath;
            process.StartInfo.UseShellExecute = false;
            process.StartInfo.ArgumentList.Add("--platform");
            process.StartInfo.ArgumentList.Add(options.Platform.ToString());
            process.StartInfo.ArgumentList.Add("--configuration");
            process.StartInfo.ArgumentList.Add(options.Configuration.ToString());
            process.Start();
            process.WaitForExit();

            if (process.ExitCode == 0)
            {
                return true;
            }

            WriteMissing($"{name} custom build tool failed with exit code {process.ExitCode}");
            return false;
        }

        private static bool TestRequiredPath(string path, string description)
        {
            if (File.Exists(path) || Directory.Exists(path))
            {
                WriteOk(description);
                return true;
            }

            WriteMissing($"{description} ({path})");
            return false;
        }

        private static bool UnknownDependency(string dependency)
        {
            WriteMissing($"Unknown dependency '{dependency}'");
            return false;
        }

        private static void WriteStep(string message)
        {
            Console.WriteLine();
            Console.WriteLine($"==> {message}");
        }

        private static void WriteOk(string message)
        {
            Console.WriteLine($"  OK  {message}");
        }

        private static void WriteMissing(string message)
        {
            Console.ForegroundColor = ConsoleColor.Red;
            Console.WriteLine($"  ERR {message}");
            Console.ResetColor();
        }

        private static void WriteError(string message)
        {
            Console.ForegroundColor = ConsoleColor.Red;
            Console.WriteLine(message);
            Console.ResetColor();
        }
    }
}
