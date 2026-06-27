using System;
using System.IO;
using ZenEditor.Cli.Sdk;
using ZenEditor.Core;
using ZenEditor.Core.Assets;

namespace ZenEditor.CLI.Commands
{
    /// <summary><c>zen cook &lt;assetPath&gt; [--out &lt;dir&gt;]</c> — アセットをランタイム形式へ cook。</summary>
    [CliCommand("cook", Description = "Cook an asset to its runtime form")]
    internal sealed class CookCommand(
        IContentMount mount, IAssetTypeRegistry types) : ICliCommand
    {
        [CliArgument(Description = "Virtual path of the asset to cook")]
        public string AssetPath { get; set; } = "";

        [CliOption("out", Description = "Cook output directory (default: <Saved>/Cooked)")]
        public string? Out { get; set; }

        public int Execute()
        {
            string virtualPath = AssetPath;
            string outDir = Out ?? EditorPaths.SavedSubDir("Cooked");

            if (!mount.TryResolve(virtualPath, out string real) || string.IsNullOrEmpty(real) || !File.Exists(real))
            {
                return CliConsole.Fail($"Asset not found: {virtualPath}");
            }
            if (!AssetFile.TryReadHeader(real, out AssetFileHeader header))
            {
                return CliConsole.Fail($"Not a Zen asset file: {real}");
            }

            if (!types.TryGetTypeByWireId(header.AssetTypeId, out Type? type) || type == null)
            {
                return CliConsole.Fail($"Asset type (id={header.AssetTypeId}) is not registered.");
            }
            if (!types.TryGetType(type, out AssetTypeDescriptor descriptor) || descriptor.Cooker == null)
            {
                return CliConsole.Fail($"Asset type '{type.Name}' has no cooker.");
            }

            // 出力先(命名/配置)はドライバ=ここが決める。in-proc/外部ともこの OutputPath へ成果物を書く。
            Directory.CreateDirectory(outDir);
            string outFile = Path.Combine(outDir, Path.GetFileNameWithoutExtension(real) + ".cooked");
            var context = new AssetCookContext
            {
                AssetFilePath = real,
                OutputPath = outFile,
                Options = descriptor.Cooker.CreateDefaultOptions(),
            };

            AssetCookResult cook = descriptor.Cooker switch
            {
                IInProcessAssetCooker inProc => inProc.Cook(context),     // クッカーが outFile へ書く
                IExternalAssetCooker external => RunExternal(external.BuildCommand(context), outFile),
                _ => AssetCookResult.Fail($"Cooker for '{type.Name}' implements neither in-process nor external."),
            };
            if (!cook.Success)
            {
                return CliConsole.Fail("Cook failed: " + string.Join("; ", cook.Errors));
            }

            long size = File.Exists(outFile) ? new FileInfo(outFile).Length : 0;
            Console.WriteLine($"Cooked: {virtualPath} -> {outFile} ({size} bytes)");
            return 0;
        }

        // 外部ツールを起動して焼く。成否は exit code + 出力ファイルの存在で判定する。
        private static AssetCookResult RunExternal(ExternalCookCommand cmd, string outputPath)
        {
            var psi = new System.Diagnostics.ProcessStartInfo(cmd.ExecutablePath)
            {
                WorkingDirectory = cmd.WorkingDirectory,
                RedirectStandardError = true,
                UseShellExecute = false,
            };
            foreach (string arg in cmd.Arguments)
            {
                psi.ArgumentList.Add(arg);
            }

            try
            {
                using System.Diagnostics.Process? proc = System.Diagnostics.Process.Start(psi);
                if (proc == null)
                {
                    return AssetCookResult.Fail($"Failed to start tool: {cmd.ExecutablePath}");
                }
                string stderr = proc.StandardError.ReadToEnd();
                bool exited;
                if (cmd.Timeout is { } t)
                {
                    exited = proc.WaitForExit((int)t.TotalMilliseconds);
                }
                else
                {
                    proc.WaitForExit();
                    exited = true;
                }
                if (!exited)
                {
                    try { proc.Kill(entireProcessTree: true); } catch { /* best effort */ }
                    return AssetCookResult.Fail($"Tool timed out: {cmd.ExecutablePath}");
                }
                if (proc.ExitCode != 0)
                {
                    return AssetCookResult.Fail($"Tool exited {proc.ExitCode}: {stderr.Trim()}");
                }
                if (!File.Exists(outputPath))
                {
                    return AssetCookResult.Fail($"Tool produced no output at '{outputPath}'.");
                }
                return AssetCookResult.Ok();
            }
            catch (Exception ex)
            {
                return AssetCookResult.Fail($"Tool launch failed ({cmd.ExecutablePath}): {ex.Message}");
            }
        }
    }
}
