using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Text;
using System.Text.RegularExpressions;
using ZenEditor.MaterialEditor.Model;

namespace ZenEditor.MaterialEditor.Compiler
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

        private readonly string? _slangcPath;

        public SlangValidator(string? slangcPath = null) => _slangcPath = slangcPath ?? FindSlangc();

        public bool IsAvailable => _slangcPath != null && File.Exists(_slangcPath);

        public IReadOnlyList<MaterialDiagnostic> Validate(SlangCompileResult compiled)
        {
            if (!IsAvailable)
            {
                return new[] { new MaterialDiagnostic(null, DiagnosticSeverity.Warning, "slangc.exe が見つからず検証をスキップしました。") };
            }

            string temp = Path.Combine(Path.GetTempPath(), $"zen_mat_{Guid.NewGuid():N}.slang");
            try
            {
                // 末尾にエントリを足すと evalMaterial も型チェックされる。本体の行番号は保たれる。
                // パラメータ有りの場合はゼロ初期化した MaterialParams を渡す(値は検証に無関係=型だけ見る)。
                string call = compiled.Parameters.Count > 0
                    ? "MaterialParams params = (MaterialParams)0; return float4(evalMaterial(params), 1.0);"
                    : "return float4(evalMaterial(), 1.0);";
                var sb = new StringBuilder(compiled.Source);
                sb.AppendLine();
                sb.AppendLine($"[shader(\"fragment\")] float4 __zenValidate() : SV_Target {{ {call} }}");
                File.WriteAllText(temp, sb.ToString());

                string output = RunSlangc(temp);
                return Parse(output, compiled.LineToNode);
            }
            catch (Exception ex)
            {
                return new[] { new MaterialDiagnostic(null, DiagnosticSeverity.Warning, $"検証に失敗: {ex.Message}") };
            }
            finally
            {
                try { File.Delete(temp); } catch { /* best effort */ }
            }
        }

        private string RunSlangc(string slangFile)
        {
            var psi = new ProcessStartInfo
            {
                FileName = _slangcPath!,
                RedirectStandardOutput = true,
                RedirectStandardError = true,
                UseShellExecute = false,
                CreateNoWindow = true,
                WorkingDirectory = Path.GetDirectoryName(_slangcPath!), // slang.dll 等を見つけるため
            };
            psi.ArgumentList.Add(slangFile);
            psi.ArgumentList.Add("-target");
            psi.ArgumentList.Add("spirv");
            psi.ArgumentList.Add("-o");
            psi.ArgumentList.Add(slangFile + ".spv");

            using var process = Process.Start(psi)!;
            string stderr = process.StandardError.ReadToEnd();
            string stdout = process.StandardOutput.ReadToEnd();
            process.WaitForExit(10000);
            try { File.Delete(slangFile + ".spv"); } catch { /* ignore */ }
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

        // AppContext.BaseDirectory から上に向かって binaries/tools/slangc.exe を探す。
        private static string? FindSlangc()
        {
            string? dir = AppContext.BaseDirectory;
            for (int i = 0; i < 12 && !string.IsNullOrEmpty(dir); i++)
            {
                string candidate = Path.Combine(dir, "binaries", "tools", "slangc.exe");
                if (File.Exists(candidate))
                {
                    return candidate;
                }
                dir = Path.GetDirectoryName(dir.TrimEnd(Path.DirectorySeparatorChar));
            }
            return null;
        }
    }
}
