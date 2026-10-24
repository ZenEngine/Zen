using System;
using System.Diagnostics;
using System.IO;
using System.Text;

namespace ZenEditor.Material.Compiler
{
    /// <summary>
    /// 生成マテリアル Slang を <c>Zen-ShaderCompiler.exe</c> で DXIL へ実コンパイルする(cook 用)。
    /// 一時ソースは OS の一時フォルダへ置き、import(ZenMaterial / MeshMaterial)は Shaders/Private を
    /// --search-path に渡して解決させる(<see cref="SlangValidator"/> と同じ方式。ソースツリーへは書かない)。
    /// 成功時は DXIL バイト列を返す。
    /// </summary>
    public sealed class MaterialPixelShaderCompiler
    {
        private readonly string? _shaderCompilerPath = SlangValidator.FindShaderCompiler();
        private readonly string? _shaderSourceDirectory = SlangValidator.FindShaderSourceDirectory();

        public bool IsAvailable =>
            _shaderCompilerPath != null && File.Exists(_shaderCompilerPath)
            && _shaderSourceDirectory != null && Directory.Exists(_shaderSourceDirectory);

        /// <summary>ソースをコンパイルし DXIL を返す。失敗は null(<paramref name="log"/> に診断)。</summary>
        public byte[]? Compile(string source, string entryPoint, out string log)
        {
            log = string.Empty;
            if (!IsAvailable)
            {
                log = "Zen-ShaderCompiler.exe または Shaders/Private が見つかりません。";
                return null;
            }

            string tempDir = Path.Combine(Path.GetTempPath(), "ZenEditorMaterialCook", Guid.NewGuid().ToString("N"));
            string temp = Path.Combine(tempDir, "Material.slang");
            try
            {
                Directory.CreateDirectory(tempDir);
                File.WriteAllText(temp, source);

                string bytecodePath = Path.Combine(tempDir, "Material.dxil");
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
                psi.ArgumentList.Add(temp);
                psi.ArgumentList.Add("--entry");
                psi.ArgumentList.Add(entryPoint);
                psi.ArgumentList.Add("--out-header");
                psi.ArgumentList.Add(Path.Combine(tempDir, "Material.g.h"));
                psi.ArgumentList.Add("--out-reflection");
                psi.ArgumentList.Add(Path.Combine(tempDir, "Material.shader.json"));
                psi.ArgumentList.Add("--out-bytecode");
                psi.ArgumentList.Add(bytecodePath);
                psi.ArgumentList.Add("--profile");
                psi.ArgumentList.Add("sm_6_6");
                psi.ArgumentList.Add("--format");
                psi.ArgumentList.Add("dxil");
                psi.ArgumentList.Add("--search-path");
                psi.ArgumentList.Add(_shaderSourceDirectory!);

                using Process process = Process.Start(psi)!;
                string stderr = process.StandardError.ReadToEnd();
                string stdout = process.StandardOutput.ReadToEnd();
                process.WaitForExit(30000);

                if (process.ExitCode != 0 || !File.Exists(bytecodePath))
                {
                    log = new StringBuilder().AppendLine(stderr).AppendLine(stdout).ToString();
                    return null;
                }
                return File.ReadAllBytes(bytecodePath);
            }
            catch (Exception ex)
            {
                log = ex.Message;
                return null;
            }
            finally
            {
                try { Directory.Delete(tempDir, recursive: true); } catch { /* best effort */ }
            }
        }
    }
}
