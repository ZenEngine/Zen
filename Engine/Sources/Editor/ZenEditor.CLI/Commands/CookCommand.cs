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
        IContentMount mount, IAssetTypeRegistry types, AssetManager manager) : ICliCommand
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

            IAsset? asset = manager.Load(real);
            if (asset == null)
            {
                return CliConsole.Fail($"Failed to load asset: {real}");
            }

            AssetCookResult cook = descriptor.Cooker.Cook(new AssetCookContext
            {
                Asset = asset,
                AssetId = header.AssetId,
                VirtualPath = virtualPath,
                OutputDirectory = outDir,
                Options = descriptor.Cooker.CreateDefaultOptions(),
            });
            if (!cook.Success)
            {
                return CliConsole.Fail("Cook failed: " + string.Join("; ", cook.Errors));
            }

            Directory.CreateDirectory(outDir);
            string outFile = Path.Combine(outDir, Path.GetFileNameWithoutExtension(real) + ".cooked");
            File.WriteAllBytes(outFile, cook.Payload);
            Console.WriteLine($"Cooked: {virtualPath} -> {outFile} ({cook.Payload.Length} bytes, {cook.RuntimeResourceType})");
            return 0;
        }
    }
}
