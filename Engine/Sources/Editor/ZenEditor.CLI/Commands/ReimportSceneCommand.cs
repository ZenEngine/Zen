using System;
using ZenEditor.Cli.Sdk;
using ZenEditor.Core.Assets;

namespace ZenEditor.CLI.Commands
{
    /// <summary>
    /// <c>zen reimport-scene &lt;source.fbx&gt; --into &lt;virtualFolder&gt;</c> —
    /// 対象フォルダの native-opaque アセット(外部ツール出力=C# で round-trip 不可)を、
    /// ソースの再インポートで<b>同一 AssetId のまま</b>焼き直す(フォーマット移行用。
    /// resave-assets が「native-opaque skipped」と報告したものの移行手段)。
    /// </summary>
    [CliCommand("reimport-scene", Description = "Reimport a scene source in place, preserving asset ids")]
    internal sealed class ReimportSceneCommand(IAssetImportService import) : ICliCommand
    {
        [CliArgument(Description = "Absolute path of the scene source (e.g. .fbx)")]
        public string SourcePath { get; set; } = string.Empty;

        [CliOption("into", Description = "Virtual folder holding the previously imported assets (e.g. /Game/Sponza)")]
        public string? Into { get; set; }

        public int Execute()
        {
            if (string.IsNullOrEmpty(Into))
            {
                Console.Error.WriteLine("--into <virtualFolder> is required.");
                return 1;
            }

            SceneReimportResult? result =
                import.ReimportSceneInPlaceAsync(Into, SourcePath).GetAwaiter().GetResult();
            if (result == null)
            {
                Console.Error.WriteLine($"Reimport failed for {SourcePath} (importer/source/tool error).");
                return 1;
            }

            foreach (string unmatched in result.Unmatched)
            {
                Console.WriteLine($"  unmatched (stays on old format): {unmatched}");
            }
            Console.WriteLine(
                $"Reimported in place: {result.Overwritten} overwritten (ids preserved), "
                + $"{result.SkippedMigrated} already-migrated skipped, {result.AdoptedNew} new adopted, "
                + $"{result.Unmatched.Count} unmatched under {Into}");
            return 0;
        }
    }
}
