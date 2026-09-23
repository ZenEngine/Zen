using System;
using System.Collections.Concurrent;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json;

namespace ZenEditor.Effect.Compile
{
    /// <summary>1 エントリのコンパイル結果。</summary>
    public sealed class EffectShaderOutput
    {
        public byte[]? Dxil { get; init; }
        public string Log { get; init; } = string.Empty;

        /// <summary>リフレクションに出たグローバル引数の名前(骨格の分 + モジュールが宣言した分)。</summary>
        public IReadOnlyList<string> GlobalParameters { get; init; } = Array.Empty<string>();

        public bool Succeeded => Dxil != null;
    }

    /// <summary>
    /// <c>Zen-ShaderCompiler.exe</c> で生成ソースを DXIL にする(一時ディレクトリに置き、<c>--search-path</c> で
    /// Engine/Shaders/Private の import を解決する)。同じソース・同じエントリは同一プロセス内でキャッシュする
    /// (取り決め側の .slang を変えたらキーが変わる)。
    /// </summary>
    public sealed class EffectShaderCompiler
    {
        private static readonly ConcurrentDictionary<string, EffectShaderOutput> Cache = new(StringComparer.Ordinal);

        private readonly string? _compilerPath;
        private readonly string? _shaderSourceDirectory;

        public EffectShaderCompiler(string? compilerPath = null, string? shaderSourceDirectory = null)
        {
            _compilerPath = compilerPath ?? FindShaderCompiler();
            _shaderSourceDirectory = shaderSourceDirectory ?? FindShaderSourceDirectory();
        }

        public bool IsAvailable =>
            _compilerPath != null && File.Exists(_compilerPath)
            && _shaderSourceDirectory != null && Directory.Exists(_shaderSourceDirectory);

        public string? CompilerPath => _compilerPath;
        public string? ShaderSourceDirectory => _shaderSourceDirectory;

        public EffectShaderOutput Compile(string source, string fileName, string entryPoint)
        {
            if (!IsAvailable)
            {
                return new EffectShaderOutput { Log = "Zen-ShaderCompiler.exe または Engine/Shaders/Private が見つかりません。" };
            }
            string key = CacheKey(source, fileName, entryPoint);
            if (Cache.TryGetValue(key, out EffectShaderOutput? cached))
            {
                return cached;
            }

            string tempDir = Path.Combine(Path.GetTempPath(), "ZenEffectCompile", Guid.NewGuid().ToString("N"));
            try
            {
                Directory.CreateDirectory(tempDir);
                string input = Path.Combine(tempDir, fileName);
                File.WriteAllText(input, source);
                string bytecode = Path.Combine(tempDir, entryPoint + ".dxil");
                string reflection = Path.Combine(tempDir, entryPoint + ".shader.json");

                var psi = new ProcessStartInfo
                {
                    FileName = _compilerPath!,
                    RedirectStandardOutput = true,
                    RedirectStandardError = true,
                    UseShellExecute = false,
                    CreateNoWindow = true,
                    WorkingDirectory = Path.GetDirectoryName(_compilerPath!),
                };
                psi.ArgumentList.Add("--input"); psi.ArgumentList.Add(input);
                psi.ArgumentList.Add("--entry"); psi.ArgumentList.Add(entryPoint);
                psi.ArgumentList.Add("--search-path"); psi.ArgumentList.Add(_shaderSourceDirectory!);
                // ヘッダは使わないが、コンパイラが 3 出力すべてを要求する。
                psi.ArgumentList.Add("--out-header"); psi.ArgumentList.Add(Path.Combine(tempDir, entryPoint + ".g.h"));
                psi.ArgumentList.Add("--out-reflection"); psi.ArgumentList.Add(reflection);
                psi.ArgumentList.Add("--out-bytecode"); psi.ArgumentList.Add(bytecode);
                psi.ArgumentList.Add("--profile"); psi.ArgumentList.Add("sm_6_6");
                psi.ArgumentList.Add("--format"); psi.ArgumentList.Add("dxil");

                using Process process = Process.Start(psi)!;
                var stderrTask = process.StandardError.ReadToEndAsync();
                string stdout = process.StandardOutput.ReadToEnd();
                string stderr = stderrTask.Result;
                if (!process.WaitForExit(120_000))
                {
                    try { process.Kill(entireProcessTree: true); } catch { /* best effort */ }
                    return new EffectShaderOutput { Log = "シェーダコンパイラが 120 秒で終わりませんでした。" };
                }

                string log = (stderr + "\n" + stdout).Trim();
                EffectShaderOutput output = process.ExitCode == 0 && File.Exists(bytecode)
                    ? new EffectShaderOutput
                    {
                        Dxil = File.ReadAllBytes(bytecode),
                        Log = log,
                        GlobalParameters = File.Exists(reflection) ? ReadGlobalNames(reflection) : Array.Empty<string>(),
                    }
                    : new EffectShaderOutput { Log = log };
                if (output.Succeeded)
                {
                    Cache[key] = output;
                }
                return output;
            }
            catch (Exception ex)
            {
                return new EffectShaderOutput { Log = ex.Message };
            }
            finally
            {
                try { Directory.Delete(tempDir, recursive: true); } catch { /* best effort */ }
            }
        }

        private static IReadOnlyList<string> ReadGlobalNames(string reflectionPath)
        {
            using JsonDocument doc = JsonDocument.Parse(File.ReadAllText(reflectionPath));
            if (!doc.RootElement.TryGetProperty("parameters", out JsonElement parameters) || parameters.ValueKind != JsonValueKind.Array)
            {
                return Array.Empty<string>();
            }
            var names = new List<string>();
            foreach (JsonElement p in parameters.EnumerateArray())
            {
                if (p.TryGetProperty("name", out JsonElement name) && name.GetString() is { } s)
                {
                    names.Add(s);
                }
            }
            return names;
        }

        private string CacheKey(string source, string fileName, string entryPoint)
        {
            using var sha = SHA256.Create();
            var sb = new StringBuilder();
            sb.Append(entryPoint).Append('\0').Append(fileName).Append('\0').Append(source).Append('\0');
            // 取り決め・骨格の .slang が変わったらキャッシュを無効にする。
            string effects = Path.Combine(_shaderSourceDirectory!, "ZnShaders", "Effects");
            if (Directory.Exists(effects))
            {
                foreach (string f in Directory.EnumerateFiles(effects, "*.slang").OrderBy(f => f, StringComparer.OrdinalIgnoreCase))
                {
                    sb.Append(f).Append(File.GetLastWriteTimeUtc(f).Ticks).Append('\0');
                }
            }
            sb.Append(File.GetLastWriteTimeUtc(_compilerPath!).Ticks);
            return Convert.ToHexString(sha.ComputeHash(Encoding.UTF8.GetBytes(sb.ToString())));
        }

        public static string? FindShaderCompiler()
        {
            foreach (DirectoryInfo dir in StartDirectories())
            {
                foreach (string candidate in new[]
                         {
                             Path.Combine(dir.FullName, "Engine", "binaries", "tools", "Zen-ShaderCompiler.exe"),
                             Path.Combine(dir.FullName, "binaries", "tools", "Zen-ShaderCompiler.exe"),
                         })
                {
                    if (File.Exists(candidate))
                    {
                        return candidate;
                    }
                }
            }
            return null;
        }

        public static string? FindShaderSourceDirectory()
        {
            foreach (DirectoryInfo dir in StartDirectories())
            {
                foreach (string candidate in new[]
                         {
                             Path.Combine(dir.FullName, "Engine", "Shaders", "Private"),
                             Path.Combine(dir.FullName, "Shaders", "Private"),
                         })
                {
                    if (File.Exists(Path.Combine(candidate, "ZnShaders", "Effects", "EffectModule.slang")))
                    {
                        return candidate;
                    }
                }
            }
            return null;
        }

        private static IEnumerable<DirectoryInfo> StartDirectories()
        {
            foreach (string start in new[] { AppContext.BaseDirectory, Directory.GetCurrentDirectory() })
            {
                for (DirectoryInfo? dir = new(start); dir != null; dir = dir.Parent)
                {
                    yield return dir;
                }
            }
        }
    }
}
