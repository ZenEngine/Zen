using System;
using System.Collections.Generic;
using System.IO;
using ZenEditor.Cli.Sdk;
using ZenEditor.Core.Assets;

namespace ZenEditor.CLI.Commands
{
    /// <summary>
    /// <c>zen resave-assets [--folder &lt;virtualFolder&gt;]</c> — スコープ配下のアセットを読み込み直し、
    /// 現行フォーマットで再保存する(フォーマット移行・メタ再書き込み用。UE の ResavePackages 相当)。
    /// </summary>
    [CliCommand("resave-assets", Description = "Re-serialize assets to the current on-disk format")]
    internal sealed class ResaveAssetsCommand(
        IContentStore content, IContentMount mount, AssetSerializer serializer) : ICliCommand
    {
        [CliOption("folder", Description = "Virtual folder to resave (default: /)")]
        public string? Folder { get; set; }

        public int Execute()
        {
            string scope = Folder ?? "/";
            int saved = 0;
            int failed = 0;

            foreach (string virtualPath in EnumerateAssets(scope))
            {
                if (!mount.TryResolve(virtualPath, out string real) || string.IsNullOrEmpty(real) || !File.Exists(real)
                    || !AssetFile.TryReadHeader(real, out AssetFileHeader header))
                {
                    failed++;
                    continue;
                }

                Asset? asset = serializer.Read(real);
                if (asset == null)
                {
                    failed++;
                    continue;
                }

                // オフラインの一括再保存なのでエディタキャッシュを経ない(AssetManager 不使用)。
                byte[] bytes = serializer.Write(asset, header.AssetId, header.EditorMetadata);
                File.WriteAllBytes(real, bytes);
                saved++;
            }

            Console.WriteLine($"Resaved {saved} asset(s)"
                + (failed > 0 ? $", {failed} failed/skipped" : string.Empty)
                + $" under {scope}");
            return failed > 0 ? 1 : 0;
        }

        private IEnumerable<string> EnumerateAssets(string folder)
        {
            foreach (string f in AssetsIn(folder))
            {
                yield return f;
            }
            foreach (string sub in content.EnumerateSubPaths(folder, SearchOption.AllDirectories))
            {
                foreach (string f in AssetsIn(sub))
                {
                    yield return f;
                }
            }
        }

        private IEnumerable<string> AssetsIn(string folder)
        {
            foreach (string f in content.EnumerateFiles(folder))
            {
                if (f.EndsWith(AssetFile.Extension, StringComparison.OrdinalIgnoreCase))
                {
                    yield return f;
                }
            }
        }
    }
}
