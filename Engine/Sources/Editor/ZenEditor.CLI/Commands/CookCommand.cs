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

            // クッカーはジョブを宣言する。in-proc はここで実行(ジョブが .znasset をロード)、
            // 外部ツール起動(slangc 等)は未対応(将来の cook ドライバで実行する)。
            AssetCookJob job = descriptor.Cooker.CreateJob(new AssetCookContext
            {
                AssetFilePath = real,
                Options = descriptor.Cooker.CreateDefaultOptions(),
            });
            if (job is not InProcessAssetCookJob inProcess)
            {
                return CliConsole.Fail("External cook jobs are not supported by this command yet.");
            }

            AssetCookResult cook = inProcess.Execute(inProcess.Context);
            if (!cook.Success)
            {
                return CliConsole.Fail("Cook failed: " + string.Join("; ", cook.Errors));
            }

            Directory.CreateDirectory(outDir);
            string outFile = Path.Combine(outDir, Path.GetFileNameWithoutExtension(real) + ".cooked");
            File.WriteAllBytes(outFile, cook.Payload);
            Console.WriteLine($"Cooked: {virtualPath} -> {outFile} ({cook.Payload.Length} bytes)");
            return 0;
        }
    }
}
