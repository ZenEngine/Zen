using Sharpmake;
using System.Collections.Generic;
using System.IO;
using System.Linq;

[module: Sharpmake.Include("Zen.*.sharpmake.cs")]
[module: Sharpmake.Include("Sources/*/*.sharpmake.cs")]
// プラグイン(Plugins/<Name>/<Native|Tests>/<Module>/)。目録と解決は Zen.Plugins.sharpmake.cs。
[module: Sharpmake.Include("Plugins/*/*/*/*.sharpmake.cs")]
[module: Sharpmake.Include("Tools/*/*.sharpmake.cs")]
[module: Sharpmake.Include("Thirdparty/*/*.sharpmake.cs")]
[module: Sharpmake.Include("Thirdparty/*/*/*.sharpmake.cs")]
[module: Sharpmake.Include("Shaders/*.sharpmake.cs")]

namespace Zen
{
    public static class Globals
    {
        public static string RootDirectory;
        public static string IntermediateDirectory { get { return Path.Combine(RootDirectory, "Intermediate"); } }
        public static string OutputDirectory { get { return Path.Combine(RootDirectory, "Binaries"); } }

        public static string ShaderCompilerInstallPath = "";

    }

    public class Arguments
    {
        public bool DisableUnity = false;

        // プラグインの選択を読むプロジェクト(.znproj の [Plugins] 表)。未指定なら各プラグインの defaultEnabled。
        public string ProjectFile = null;

        [CommandLine.Option("project", @"/project('Samples/Sandbox/Sandbox.znproj')")]
        public void SetProjectFile(string projectFile)
        {
            ProjectFile = projectFile;
        }

        [CommandLine.Option("disableunity", @"/disableunity")]
        public void DisableUnityBuild()
        {
            DisableUnity = true;
        }

        // Windows→Linux クロス(ヘッドレス/NullRHI)の生成を有効化する。未指定なら Windows のみ(従来どおり)。
        public bool EnableLinux = false;

        [CommandLine.Option("linux", @"/linux")]
        public void EnableLinuxBuild()
        {
            if (BuildFeatureFlags.EnableLinuxCrossCompile)
            {
                EnableLinux = true;
                return;
            }

            System.Console.WriteLine("Linux cross compile is currently disabled. Skipping /linux target generation.");
        }

    }

    public static class Main
    {
        private static void ConfigureRootDirectory()
        {
            FileInfo fileInfo = Util.GetCurrentSharpmakeFileInfo();
            Globals.RootDirectory = Util.SimplifyPath(fileInfo.DirectoryName);
        }

        private static void ConfigureAutoCleanup()
        {
            Util.FilesAutoCleanupActive = true;
            Util.FilesAutoCleanupDBPath = Path.Combine(Globals.IntermediateDirectory, "sharpmake");

            if (!Directory.Exists(Util.FilesAutoCleanupDBPath))
                Directory.CreateDirectory(Util.FilesAutoCleanupDBPath);
        }

        public static readonly Arguments Arguments = new ();

        // Sharpmake@0.20.0 の回帰回避: Linux で makefile 生成する際、リンカはコンパイラ経由で呼ぶべき。
        // (HelloLinux サンプルと同じワークアラウンド)。
        private static void OverrideLinuxPlatformDescriptor()
        {
            //var platformDescriptor = (Linux.LinuxPlatform)PlatformRegistry.Get<IPlatformDescriptor>(Platform.linux);
            //platformDescriptor.IsLinkerInvokedViaCompiler = true;
        }

        [Sharpmake.Main]
        public static void SharpmakeMain(Sharpmake.Arguments arguments)
        {
            CommandLine.ExecuteOnObject(Arguments);

            ConfigureRootDirectory();
            ConfigureAutoCleanup();

            // プラグインの定義(.zplugin)+ プロジェクトの選択 → 解決結果(Intermediate/Plugins/ResolvedPlugins.json)と
            // 起動一覧の生成ヘッダ。不正ならここで生成を止める(Docs/Design/Plugins.md §3)。
            PluginCatalog.Initialize(Arguments.ProjectFile);

            string shaderCompilerExePath = Util.PathGetAbsolute(Globals.RootDirectory, @"binaries\tools");
            Globals.ShaderCompilerInstallPath = Path.Combine(shaderCompilerExePath, "slangc.exe");

            KitsRootPaths.SetUseKitsRootForDevEnv(DevEnv.vs2026, KitsRootEnum.KitsRoot10, Options.Vc.General.WindowsTargetPlatformVersion.v10_0_26100_0);

            if (BuildFeatureFlags.EnableLinuxCrossCompile && Arguments.EnableLinux)
            {
                OverrideLinuxPlatformDescriptor();
            }

            // clang-tidy 用に Debug 構成の compile_commands.json を生成する(コード品質ロードマップ④)。
            // MSVCビルドはそのまま。clang-tidy はこのコンパイルDBを読んで静的解析する。
            arguments.Builder.EventPostSolutionLink += GenerateCompileCommandsDatabase;

            // ホストツール(cook/import)のソース閉包マニフェスト(<ツール>.stamp.json)を binaries/tools へ
            // 出力する。エディタの EngineTools.ToolSourceStamp が cook キャッシュキーに使う。
            arguments.Builder.EventPostSolutionLink += ToolStampManifest.Generate;

            // モジュール依存の規則(役割ごとの一般ルール + Zen 固有の禁止経路 + プラグイン)。違反は生成エラー。
            arguments.Builder.EventPostSolutionLink += ArchitectureValidator.Validate;

            arguments.Generate<ZenSolution>();
            arguments.Generate<ZenToolsSolution>();
        }

        // Debug 構成の全プロジェクトのコンパイルコマンドを Engine/Intermediate/compile_commands.json へ出力する。
        private static void GenerateCompileCommandsDatabase(Solution solution)
        {
            if (solution is not ZenSolution)
            {
                return;
            }

            Builder builder = Builder.Instance;
            if (builder == null)
            {
                return;
            }

            IEnumerable<Project.Configuration> configs = solution.Configurations
                .Where(c => c.Target.GetFragment<Optimization>() == Optimization.Debug)
                .SelectMany(c => c.IncludedProjectInfos.Select(pi => pi.Configuration));

            new Sharpmake.Generators.JsonCompilationDatabase.JsonCompilationDatabase().Generate(
                builder,
                Globals.IntermediateDirectory,
                configs,
                Sharpmake.Generators.JsonCompilationDatabase.CompileCommandFormat.Arguments,
                new List<string>(),
                new List<string>());

            StripPrecompiledHeaderArguments(Path.Combine(Globals.IntermediateDirectory, "compile_commands.json"));
        }

        // clang-tidy / clangd はMSVC形式のPCH(/Fp の参照先 .pch)を読めず失敗するため、compile_commands.json
        // からPCH「使用」フラグ(/Yu /Yc /Fp)だけ除去する。/FI(強制include)は残し、PCHでforce-include
        // されるヘッダに依存するTUもclang-tidyで解析できるようにする。実ビルド(MSVC)のPCHには影響しない。
        private static void StripPrecompiledHeaderArguments(string databasePath)
        {
            if (!File.Exists(databasePath))
            {
                return;
            }

            System.Text.Json.Nodes.JsonNode root = System.Text.Json.Nodes.JsonNode.Parse(File.ReadAllText(databasePath));
            if (root is not System.Text.Json.Nodes.JsonArray entries)
            {
                return;
            }

            foreach (System.Text.Json.Nodes.JsonNode entry in entries)
            {
                if (entry?["arguments"] is not System.Text.Json.Nodes.JsonArray arguments)
                {
                    continue;
                }

                for (int i = arguments.Count - 1; i >= 0; --i)
                {
                    string argument = arguments[i]?.GetValue<string>() ?? string.Empty;
                    if (argument.StartsWith("/Yu") || argument.StartsWith("/Yc") || argument.StartsWith("/Fp"))
                    {
                        arguments.RemoveAt(i);
                    }
                }
            }

            File.WriteAllText(databasePath, root.ToJsonString(new System.Text.Json.JsonSerializerOptions { WriteIndented = true }));
        }
    }
}
