using System;
using System.Collections.Generic;
using System.IO;
using System.Threading.Tasks;
using Microsoft.Extensions.DependencyInjection;
using ZenEditor.Core;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Modules;

namespace ZenEditor.CLI
{
    /// <summary>
    /// Zen Editor のヘッドレス CLI。エディタ(Avalonia)を一切引かず、共有データ層
    /// (<see cref="DataModules"/>)だけでアセットの import / cook を行う。CI・バッチ用。
    /// </summary>
    internal static class Program
    {
        private static async Task<int> Main(string[] args)
        {
            var rest = new List<string>(args);
            if (rest.Count == 0 || rest[0] is "-h" or "--help" or "help")
            {
                PrintUsage();
                return rest.Count == 0 ? 1 : 0;
            }

            string command = rest[0];
            rest.RemoveAt(0);

            // コンテンツルート: --project <znproj>(起点固定) を優先。無ければ --content <dir> / ZEN_ENGINE_DIR/Assets。
            // レイアウトは static な EditorPaths(UE FPaths 相当)を起動時に一度構成する。
            var roots = new List<PathPair>();
            string? projectPath = TakeOption(rest, "--project");
            if (projectPath != null)
            {
                if (!ZenProject.TryLoad(projectPath, out _))
                {
                    return Fail($"Project not found or invalid: {projectPath}");
                }
                EditorPaths.ConfigureForProject(AppContext.BaseDirectory, projectPath);
                roots.AddRange(EditorPaths.ContentRoots); // /Game → Project/Assets
            }
            else
            {
                string? contentDir = TakeOption(rest, "--content") ?? DefaultContentDir();
                if (string.IsNullOrEmpty(contentDir) || !Directory.Exists(contentDir))
                {
                    return Fail($"Content directory not found. Pass --project <file.znproj> or --content <dir> or set ZEN_ENGINE_DIR. (got: {contentDir ?? "<none>"})");
                }
                EditorPaths.Configure(AppContext.BaseDirectory, string.Empty); // プロジェクト無し: Saved はエンジン直下
                roots.Add(new PathPair { RootPath = "/Assets", ContentPath = PathHelper.Normalize(contentDir) });
            }

            // ヘッドレス composition: データ層モジュールだけを登録(UI 無し)+ マウント表。
            var services = new ServiceCollection();
            ModuleManager.RegisterAll(services, DataModules.Create());
            services.AddSingleton<IContentMount>(new ContentMount(roots));
            using ServiceProvider provider = services.BuildServiceProvider();

            // 索引を構築(import 先フォルダの存在判定 / cook の解決に必要)。
            await provider.GetRequiredService<IContentStore>().ScanAsync();

            try
            {
                return command switch
                {
                    "import" => RunImport(provider, rest),
                    "cook" => RunCook(provider, rest),
                    _ => Fail($"Unknown command '{command}'. Use --help."),
                };
            }
            catch (Exception ex)
            {
                return Fail(ex.Message);
            }
        }

        // zen import <sourceFile> [--into <virtualFolder>]
        private static int RunImport(IServiceProvider provider, List<string> args)
        {
            string into = TakeOption(args, "--into") ?? "/Assets";
            if (args.Count == 0)
            {
                return Fail("import: missing <sourceFile>. Usage: zen import <sourceFile> [--into <virtualFolder>]");
            }

            string source = Path.GetFullPath(args[0]);
            if (!File.Exists(source))
            {
                return Fail($"Source file not found: {source}");
            }

            string? result = provider.GetRequiredService<IAssetImportService>().ImportInto(into, source);
            if (result == null)
            {
                return Fail($"Import failed (no importer for the extension, or write failed): {source}");
            }
            Console.WriteLine($"Imported: {result}");
            return 0;
        }

        // zen cook <assetVirtualPath> [--out <dir>]
        private static int RunCook(IServiceProvider provider, List<string> args)
        {
            string outDir = TakeOption(args, "--out") ?? EditorPaths.SavedSubDir("Cooked");
            if (args.Count == 0)
            {
                return Fail("cook: missing <assetVirtualPath>. Usage: zen cook <assetVirtualPath> [--out <dir>]");
            }
            string virtualPath = args[0];

            IContentMount mount = provider.GetRequiredService<IContentMount>();
            if (!mount.TryResolve(virtualPath, out string real) || string.IsNullOrEmpty(real) || !File.Exists(real))
            {
                return Fail($"Asset not found: {virtualPath}");
            }
            if (!AssetFile.TryReadHeader(real, out AssetFileHeader header))
            {
                return Fail($"Not a Zen asset file: {real}");
            }

            IAssetTypeRegistry types = provider.GetRequiredService<IAssetTypeRegistry>();
            if (!types.TryGetTypeByWireId(header.AssetTypeId, out Type? type) || type == null)
            {
                return Fail($"Asset type (id={header.AssetTypeId}) is not registered.");
            }
            if (!types.TryGetType(type, out AssetTypeDescriptor descriptor) || descriptor.Cooker == null)
            {
                return Fail($"Asset type '{type.Name}' has no cooker.");
            }

            IAsset? asset = provider.GetRequiredService<AssetManager>().Load(real);
            if (asset == null)
            {
                return Fail($"Failed to load asset: {real}");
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
                return Fail("Cook failed: " + string.Join("; ", cook.Errors));
            }

            Directory.CreateDirectory(outDir);
            string outFile = Path.Combine(outDir, Path.GetFileNameWithoutExtension(real) + ".cooked");
            File.WriteAllBytes(outFile, cook.Payload);
            Console.WriteLine($"Cooked: {virtualPath} -> {outFile} ({cook.Payload.Length} bytes, {cook.RuntimeResourceType})");
            return 0;
        }

        private static string? DefaultContentDir()
        {
            string? engine = Environment.GetEnvironmentVariable("ZEN_ENGINE_DIR");
            return string.IsNullOrEmpty(engine) ? null : Path.Combine(engine, "Assets");
        }

        // "--name value" を取り出してリストから除去する(無ければ null)。
        private static string? TakeOption(List<string> args, string name)
        {
            int i = args.IndexOf(name);
            if (i < 0 || i + 1 >= args.Count)
            {
                return null;
            }
            string value = args[i + 1];
            args.RemoveRange(i, 2);
            return value;
        }

        private static int Fail(string message)
        {
            Console.Error.WriteLine("error: " + message);
            return 1;
        }

        private static void PrintUsage()
        {
            Console.WriteLine(
                """
                zen - Zen Editor headless CLI (import / cook). No UI (Avalonia).

                Usage:
                  zen import <sourceFile>      [--into <virtualFolder>] [--content <dir>]
                  zen cook   <assetVirtualPath> [--out <dir>]           [--content <dir>]

                Options:
                  --content <dir>   Content root mapped to "/Assets" (default: %ZEN_ENGINE_DIR%/Assets)
                  --into <folder>   Target virtual folder for import (default: /Assets)
                  --out <dir>       Cook output directory (default: <exe>/Cooked)
                """);
        }
    }
}
