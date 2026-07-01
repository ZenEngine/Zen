using System;
using System.Diagnostics;
using System.IO;
using ZenEditor.Cli.Sdk;
using ZenEditor.Core;

namespace ZenEditor.CLI.Commands
{
    /// <summary>
    /// <c>zen --project &lt;znproj&gt; schema [--out &lt;path&gt;] [--runtime &lt;Zen-Entry.exe&gt;]</c>
    /// — ネイティブランタイムの <c>--run=SchemaDump</c> を起動してリフレクションスキーマを生成する。
    ///
    /// 出力先(<c>--out</c>)は既定で <see cref="EditorPaths.ReflectionSchemaFile"/>。
    /// <c>--project</c> を与えると <c>&lt;ProjectDir&gt;/Intermediate/Reflection/schema.json</c>(プロジェクト
    /// ルート相対)になり、エディタ/CLI が読む場所と完全に一致する。ネイティブ側は <c>--out</c> をそのまま
    /// 採用するため、生成位置はビルド構成に依存しない(呼び出し側がパスを確定する)。
    /// </summary>
    [CliCommand("schema", Description = "Generate the reflection schema via the native SchemaDump commandlet")]
    internal sealed class SchemaCommand : ICliCommand
    {
        [CliOption("out", Description = "Output path (default: <Project>/Intermediate/Reflection/schema.json)")]
        public string? Out { get; set; }

        [CliOption("runtime", Description = "Path to Zen-Entry.exe (default: $ZEN_RUNTIME_EXE, then $ZEN_ENGINE_DIR/Binaries)")]
        public string? Runtime { get; set; }

        public int Execute()
        {
            // 呼び出し側がプロジェクトルート相対の out を確定する(ネイティブはこれをそのまま使う)。
            string outPath = string.IsNullOrEmpty(Out) ? EditorPaths.ReflectionSchemaFile : PathHelper.Normalize(Out);

            string? runtime = ResolveRuntimeExe();
            if (runtime == null)
            {
                return CliConsole.Fail(
                    "Zen-Entry.exe が見つかりません。--runtime <path> を指定するか、環境変数 ZEN_RUNTIME_EXE / ZEN_ENGINE_DIR を設定してください。");
            }

            Directory.CreateDirectory(Path.GetDirectoryName(outPath)!);

            var psi = new ProcessStartInfo(runtime)
            {
                WorkingDirectory = Path.GetDirectoryName(runtime) ?? ".",
                RedirectStandardError = true,
                RedirectStandardOutput = true,
                UseShellExecute = false,
            };
            // ネイティブ CommandLine は "--key=value" 形式(先頭の '=' で分割)。--out= に絶対パスを渡す。
            psi.ArgumentList.Add("--run=SchemaDump");
            psi.ArgumentList.Add($"--out={outPath}");

            try
            {
                using Process? proc = Process.Start(psi);
                if (proc == null)
                {
                    return CliConsole.Fail($"Failed to start runtime: {runtime}");
                }

                string stdout = proc.StandardOutput.ReadToEnd();
                string stderr = proc.StandardError.ReadToEnd();
                if (!proc.WaitForExit(60_000))
                {
                    try { proc.Kill(entireProcessTree: true); } catch { /* best effort */ }
                    return CliConsole.Fail($"SchemaDump timed out: {runtime}");
                }
                if (proc.ExitCode != 0)
                {
                    return CliConsole.Fail($"SchemaDump exited {proc.ExitCode}: {stderr.Trim()}{stdout.Trim()}");
                }
                if (!File.Exists(outPath))
                {
                    return CliConsole.Fail($"SchemaDump produced no output at '{outPath}'.");
                }

                long size = new FileInfo(outPath).Length;
                Console.WriteLine($"Schema generated: {outPath} ({size} bytes)");
                return 0;
            }
            catch (Exception ex)
            {
                return CliConsole.Fail($"SchemaDump launch failed ({runtime}): {ex.Message}");
            }
        }

        // ランタイム exe を解決する: --runtime → $ZEN_RUNTIME_EXE → $ZEN_ENGINE_DIR 配下の既知パス。
        private string? ResolveRuntimeExe()
        {
            if (!string.IsNullOrEmpty(Runtime))
            {
                return File.Exists(Runtime) ? Runtime : null;
            }

            string? env = Environment.GetEnvironmentVariable("ZEN_RUNTIME_EXE");
            if (!string.IsNullOrEmpty(env) && File.Exists(env))
            {
                return env;
            }

            string? engine = Environment.GetEnvironmentVariable("ZEN_ENGINE_DIR");
            if (!string.IsNullOrEmpty(engine))
            {
                string[] candidates =
                {
                    Path.Combine(engine, "Binaries", "win64", "Debug", "Zen-Entry.exe"),
                    Path.Combine(engine, "Binaries", "win64", "Profile", "Zen-Entry.exe"),
                    Path.Combine(engine, "Binaries", "win64", "Retail", "Zen-Entry.exe"),
                    Path.Combine(engine, "binaries", "win64", "Zen-Entry.exe"),
                };
                foreach (string candidate in candidates)
                {
                    if (File.Exists(candidate))
                    {
                        return candidate;
                    }
                }
            }

            return null;
        }
    }
}
