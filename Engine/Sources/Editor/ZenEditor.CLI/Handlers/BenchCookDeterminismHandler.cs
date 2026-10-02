using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Text.Json;
using System.Threading.Tasks;
using ZenEditor.CLI.Bench;
using ZenEditor.Core;
using ZenEditor.Core.Assets;
using ZenEditor.Operations;
using ZenEditor.Operations.Contracts;

namespace ZenEditor.CLI.Handlers
{
    /// <summary>
    /// <c>bench.cook-determinism</c> の headless 実装。Debug と Profile の cook 用ツールで、同じアセットを別々の空の cook キャッシュへ
    /// cook し(それぞれ新しいプロセス。<c>ZEN_COOK_TOOLS_CONFIG</c> と <c>ZEN_COOK_CACHE_DIR</c> を渡す)、出力を比べる。
    /// 比べるのは product(<c>Cooked/*.znasset</c>)と CAS の実体(<c>Cooked/cas/*</c>)。記録(<c>.cookmanifest</c>)は比べない
    /// (product のハッシュを持つので product の一致で足りる。依存の記録の順序などで差が出ても出力の正しさには関わらない)。
    /// 一致しなければ非ゼロ終了し、両方の置き場を残す(調査用)。
    /// </summary>
    internal sealed class BenchCookDeterminismHandler : IOperationHandler<BenchCookDeterminismRequest, BenchCookDeterminismResponse>
    {
        private static readonly string[] Configurations = { "debug", "profile" };

        private static readonly JsonSerializerOptions Json = new() { WriteIndented = true, PropertyNamingPolicy = JsonNamingPolicy.CamelCase };

        public async Task<BenchCookDeterminismResponse> HandleAsync(BenchCookDeterminismRequest request, OperationContext context)
        {
            if (!EditorPaths.HasProject)
            {
                throw new OperationException("bench cook-determinism requires a project (--project <dir|.znproj>).",
                    OperationExitCode.InvalidArguments);
            }
            string stamp = DateTime.Now.ToString("yyyyMMdd-HHmmss", CultureInfo.InvariantCulture);
            string root = Path.Combine(EditorPaths.SavedDir, "Bench", "cook-determinism", stamp);
            var failures = new List<string>();
            foreach (string configuration in Configurations)
            {
                string cache = Path.Combine(root, configuration);
                Directory.CreateDirectory(cache);
                var arguments = new List<string> { "--project", EditorPaths.ProjectFile, "cook", request.AssetPath, "--runtime" };
                if (request.Closure)
                {
                    arguments.Add("--closure");
                }
                context.Info($"[cook-determinism] cooking with the {configuration} cook tools -> {cache}");
                BenchChildProcess.Result result = await BenchChildProcess.RunSelfAsync(
                    arguments,
                    new Dictionary<string, string>
                    {
                        [EngineTools.CookToolsConfigurationVariable] = configuration,
                        [EditorPaths.CookCacheDirVariable] = cache,
                    },
                    TimeSpan.FromSeconds(Math.Max(1, request.TimeoutSeconds)),
                    context.Cancellation);
                if (result.StopNote != null)
                {
                    failures.Add($"{configuration}: {result.StopNote}");
                }
                else if (result.ExitCode != 0)
                {
                    failures.Add($"{configuration}: cook exited with {result.ExitCode}: {result.Stdout.Trim()}");
                }
                if (!result.ProcessesGone)
                {
                    failures.Add($"{configuration}: the child process tree did not exit");
                }
            }
            if (failures.Count > 0)
            {
                throw new OperationException("cook failed, nothing compared: " + string.Join("; ", failures) + $" (caches kept: {root})");
            }

            Comparison comparison = Compare(Path.Combine(root, "debug", "Cooked"), Path.Combine(root, "profile", "Cooked"));
            string reportFile = Path.Combine(root, "report.json");
            await File.WriteAllTextAsync(reportFile, JsonSerializer.Serialize(comparison, Json));

            var lines = new List<string>
            {
                $"cook-determinism: {request.AssetPath}{(request.Closure ? " (closure)" : string.Empty)}",
                $"  compared {comparison.Compared} file(s): mismatched {comparison.Mismatched.Count}, "
                + $"only in debug {comparison.OnlyInDebug.Count}, only in profile {comparison.OnlyInProfile.Count}",
            };
            lines.AddRange(comparison.Mismatched.Take(20).Select(m => $"  differs: {m}"));
            lines.AddRange(comparison.OnlyInDebug.Take(10).Select(m => $"  only in debug: {m}"));
            lines.AddRange(comparison.OnlyInProfile.Take(10).Select(m => $"  only in profile: {m}"));
            lines.Add($"  -> {reportFile}");

            bool identical = comparison.Compared > 0 && comparison.Mismatched.Count == 0
                && comparison.OnlyInDebug.Count == 0 && comparison.OnlyInProfile.Count == 0;
            if (!identical)
            {
                foreach (string line in lines)
                {
                    context.Info(line);
                }
                throw new OperationException(
                    comparison.Compared == 0
                        ? $"no cooked output to compare (caches kept: {root})"
                        : $"cook outputs differ between the Debug and Profile cook tools (caches kept: {root})");
            }
            if (!request.Keep)
            {
                foreach (string configuration in Configurations)
                {
                    TryDeleteDirectory(Path.Combine(root, configuration), context.Info);
                }
            }
            return new BenchCookDeterminismResponse(request.AssetPath, comparison.Compared, 0, 0, 0, reportFile, lines);
        }

        internal sealed record Comparison(int Compared, List<string> Mismatched, List<string> OnlyInDebug, List<string> OnlyInProfile);

        /// <summary>2 つの Cooked フォルダの product と CAS の実体を、相対パスごとにバイト単位で比べる。</summary>
        internal static Comparison Compare(string debugCooked, string profileCooked)
        {
            Dictionary<string, string> debug = ListOutputs(debugCooked);
            Dictionary<string, string> profile = ListOutputs(profileCooked);
            var mismatched = new List<string>();
            int compared = 0;
            foreach ((string relative, string debugPath) in debug.OrderBy(p => p.Key, StringComparer.Ordinal))
            {
                if (!profile.TryGetValue(relative, out string? profilePath))
                {
                    continue;
                }
                compared++;
                if (!FilesEqual(debugPath, profilePath))
                {
                    mismatched.Add(relative);
                }
            }
            return new Comparison(
                compared,
                mismatched,
                debug.Keys.Except(profile.Keys).OrderBy(k => k, StringComparer.Ordinal).ToList(),
                profile.Keys.Except(debug.Keys).OrderBy(k => k, StringComparer.Ordinal).ToList());
        }

        private static Dictionary<string, string> ListOutputs(string cooked)
        {
            var outputs = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
            if (!Directory.Exists(cooked))
            {
                return outputs;
            }
            foreach (string path in Directory.EnumerateFiles(cooked, "*", SearchOption.AllDirectories))
            {
                string relative = Path.GetRelativePath(cooked, path).Replace('\\', '/');
                bool product = relative.EndsWith(AssetFile.Extension, StringComparison.OrdinalIgnoreCase) && !relative.Contains('/');
                bool casBlob = relative.StartsWith(AssetCas.DirectoryName + "/", StringComparison.OrdinalIgnoreCase);
                if (product || casBlob)
                {
                    outputs[relative] = path;
                }
            }
            return outputs;
        }

        private static bool FilesEqual(string a, string b)
        {
            var infoA = new FileInfo(a);
            var infoB = new FileInfo(b);
            return infoA.Length == infoB.Length
                && string.Equals(AssetHash.OfFileHex(a), AssetHash.OfFileHex(b), StringComparison.Ordinal);
        }

        private static void TryDeleteDirectory(string directory, Action<string> info)
        {
            try
            {
                Directory.Delete(directory, recursive: true);
            }
            catch (Exception e) when (e is IOException or UnauthorizedAccessException)
            {
                info($"[cook-determinism] warning: could not delete {directory}: {e.Message}");
            }
        }
    }
}
