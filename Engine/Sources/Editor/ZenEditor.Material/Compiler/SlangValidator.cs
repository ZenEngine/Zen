using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Text;
using System.Text.RegularExpressions;
using ZenEditor.Material.Model;

namespace ZenEditor.Material.Compiler
{
    /// <summary>
    /// 生成した Slang を <c>slangc.exe</c> で実コンパイルして検証し、診断を**由来ノード**へ対応づける。
    /// 生成ソースの末尾にフラグメントエントリを足して slangc に型チェックさせ、エラー行を
    /// <see cref="SlangCompileResult.LineToNode"/> で逆引きする。
    /// </summary>
    public sealed class SlangValidator
    {
        // "error[E....]: msg" / "warning: msg"
        private static readonly Regex MessageLine =
            new(@"^\s*(error|warning)(\[[^\]]*\])?:\s*(.*)$", RegexOptions.Compiled);

        // " --> file.slang:LINE:COL"
        private static readonly Regex LocationLine =
            new(@"-->\s*.*?:(\d+):\d+", RegexOptions.Compiled);

        private readonly string? _shaderCompilerPath;
        private readonly string? _shaderSourceDirectory;

        public SlangValidator(string? shaderCompilerPath = null)
        {
            _shaderCompilerPath = shaderCompilerPath ?? FindShaderCompiler();
            _shaderSourceDirectory = FindShaderSourceDirectory();
        }

        /// <summary>import 解決に使うシェーダソースのルート(Shaders/Private)。見つからなければ null。ここへは書き込まない。</summary>
        public string? ShaderSourceDirectory => _shaderSourceDirectory;

        public bool IsAvailable =>
            _shaderCompilerPath != null
            && File.Exists(_shaderCompilerPath)
            && _shaderSourceDirectory != null
            && Directory.Exists(_shaderSourceDirectory);

        public IReadOnlyList<MaterialDiagnostic> Validate(SlangCompileResult compiled)
        {
            if (!IsAvailable)
            {
                return new[] { new MaterialDiagnostic(null, DiagnosticSeverity.Warning, "Zen-ShaderCompiler.exe または ZenMaterial.slang が見つからず検証をスキップしました。") };
            }

            // 一時ソースは OS の一時フォルダへ置き、import(ZnShaders.*)は --search-path で解決させる。
            // シェーダのソースツリー(Shaders/Private)へ書くと、プロセスが途中で落ちた/殺されたときに残骸が残り、
            // ShaderBuild がそれを本物のシェーダとして拾ってビルドが壊れる(Custom ノードの壊れたコード等)。
            string tempDir = Path.Combine(Path.GetTempPath(), "ZenEditorMaterialValidation", Guid.NewGuid().ToString("N"));
            string temp = Path.Combine(tempDir, "MaterialValidation.slang");
            try
            {
                Directory.CreateDirectory(tempDir);

                // 末尾にエントリを足すと GeneratedMaterial も型チェックされる。本体の行番号は保たれる。
                var sb = new StringBuilder(compiled.Source);
                sb.AppendLine();
                sb.AppendLine("[shader(\"fragment\")]");
                sb.AppendLine("float4 __zenValidate() : SV_Target");
                sb.AppendLine("{");
                sb.AppendLine("    SurfaceContext ctx = (SurfaceContext)0;");
                sb.AppendLine("    ctx.normalWS = float3(0.0, 0.0, 1.0);");
                sb.AppendLine("    GeneratedMaterialParams params = (GeneratedMaterialParams)0;");
                sb.AppendLine("    GeneratedMaterial material;");
                sb.AppendLine("    MaterialSurface surface = material.evalSurface(ctx, params);");
                sb.AppendLine("    return float4(surface.baseColor + surface.emissive, surface.alpha);");
                sb.AppendLine("}");
                File.WriteAllText(temp, sb.ToString());

                string output = RunShaderCompiler(temp, tempDir);
                return Parse(output, compiled.LineToNode);
            }
            catch (Exception ex)
            {
                return new[] { new MaterialDiagnostic(null, DiagnosticSeverity.Warning, $"検証に失敗: {ex.Message}") };
            }
            finally
            {
                try { Directory.Delete(tempDir, recursive: true); } catch { /* best effort */ }
            }
        }

        private string RunShaderCompiler(string slangFile, string outputDir)
        {
            var psi = new ProcessStartInfo
            {
                FileName = _shaderCompilerPath!,
                RedirectStandardOutput = true,
                RedirectStandardError = true,
                UseShellExecute = false,
                CreateNoWindow = true,
                WorkingDirectory = Path.GetDirectoryName(_shaderCompilerPath!), // slang.dll 等を見つけるため
            };
            psi.ArgumentList.Add("--input");
            psi.ArgumentList.Add(slangFile);
            psi.ArgumentList.Add("--entry");
            psi.ArgumentList.Add("__zenValidate");
            psi.ArgumentList.Add("--out-header");
            psi.ArgumentList.Add(Path.Combine(outputDir, "MaterialValidation.h"));
            psi.ArgumentList.Add("--out-reflection");
            psi.ArgumentList.Add(Path.Combine(outputDir, "MaterialValidation.shader.json"));
            psi.ArgumentList.Add("--out-bytecode");
            psi.ArgumentList.Add(Path.Combine(outputDir, "MaterialValidation.dxil"));
            psi.ArgumentList.Add("--profile");
            psi.ArgumentList.Add("sm_6_6");
            psi.ArgumentList.Add("--format");
            psi.ArgumentList.Add("dxil");
            psi.ArgumentList.Add("--search-path");
            psi.ArgumentList.Add(_shaderSourceDirectory!);

            using var process = Process.Start(psi)!;
            string stderr = process.StandardError.ReadToEnd();
            string stdout = process.StandardOutput.ReadToEnd();
            process.WaitForExit(10000);
            return stderr + "\n" + stdout;
        }

        private static IReadOnlyList<MaterialDiagnostic> Parse(string output, IReadOnlyDictionary<int, MaterialNode> lineToNode)
        {
            var diagnostics = new List<MaterialDiagnostic>();
            string[] lines = output.Replace("\r", string.Empty).Split('\n');

            for (int i = 0; i < lines.Length; i++)
            {
                Match msg = MessageLine.Match(lines[i]);
                if (!msg.Success)
                {
                    continue;
                }
                DiagnosticSeverity severity = msg.Groups[1].Value == "warning"
                    ? DiagnosticSeverity.Warning
                    : DiagnosticSeverity.Error;
                string message = msg.Groups[3].Value.Trim();

                // 直後数行に "--> file:line:col" があれば行番号 → ノードへ。
                MaterialNode? node = null;
                for (int j = i + 1; j < Math.Min(i + 4, lines.Length); j++)
                {
                    Match loc = LocationLine.Match(lines[j]);
                    if (loc.Success && int.TryParse(loc.Groups[1].Value, out int srcLine))
                    {
                        lineToNode.TryGetValue(srcLine, out node);
                        break;
                    }
                }
                diagnostics.Add(new MaterialDiagnostic(node, severity, message));
            }
            return diagnostics;
        }

        // AppContext.BaseDirectory から上に向かって Zen-ShaderCompiler.exe を探す。
        internal static string? FindShaderCompiler()
        {
            foreach (string start in StartDirectories())
            {
                string? dir = start;
                for (int i = 0; i < 12 && !string.IsNullOrEmpty(dir); i++)
                {
                    string[] candidates =
                    {
                        Path.Combine(dir, "Engine", "Binaries", "tools", "Zen-ShaderCompiler.exe"),
                        Path.Combine(dir, "Engine", "Binaries", "Tools", "Zen-ShaderCompiler.exe"),
                        Path.Combine(dir, "Binaries", "tools", "Zen-ShaderCompiler.exe"),
                        Path.Combine(dir, "binaries", "tools", "Zen-ShaderCompiler.exe"),
                    };
                    foreach (string candidate in candidates)
                    {
                        if (File.Exists(candidate))
                        {
                            return candidate;
                        }
                    }
                    dir = Path.GetDirectoryName(dir.TrimEnd(Path.DirectorySeparatorChar));
                }
            }
            return null;
        }

        internal static string? FindShaderSourceDirectory()
        {
            foreach (string start in StartDirectories())
            {
                string? dir = start;
                for (int i = 0; i < 12 && !string.IsNullOrEmpty(dir); i++)
                {
                    string[] candidates =
                    {
                        Path.Combine(dir, "Engine", "Shaders", "Private"),
                        Path.Combine(dir, "Shaders", "Private"),
                    };
                    foreach (string candidate in candidates)
                    {
                        // 目印はシェーダ再編後の配置(ZnShaders/Scene/ZenMaterial.slang)。
                        if (File.Exists(Path.Combine(candidate, "ZnShaders", "Scene", "ZenMaterial.slang")))
                        {
                            return candidate;
                        }
                    }
                    dir = Path.GetDirectoryName(dir.TrimEnd(Path.DirectorySeparatorChar));
                }
            }
            return null;
        }

        private static IEnumerable<string> StartDirectories()
        {
            yield return AppContext.BaseDirectory;
            yield return Directory.GetCurrentDirectory();
        }
    }
}
