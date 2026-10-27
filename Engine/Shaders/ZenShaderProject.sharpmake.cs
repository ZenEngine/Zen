using Sharpmake;
using System.IO;

namespace Zen
{
    public abstract class ZenShaderProject : CommonProject
    {
        protected string ManifestPath = "";
        protected string ShaderSourceRoot = "";
        protected string GeneratedDir = "";
        protected string ShaderTarget = "windows-dx12";

        protected ZenShaderProject()
        {
            SourceFilesExtensions.Add(".slang");
            SourceFilesExtensions.Add(".toml");
        }

        protected void AddZenShaderBuildStep(Configuration conf, CommonTarget target)
        {
            conf.Output = Configuration.OutputType.None;

            // ステップが呼ぶ Zen-ShaderBuild.exe を先に作る(順序だけの依存)。ツールは Debug の 1 構成だけなので、その構成を
            // 明示する。無いとツールの無いまっさらな環境(CI)の並列ビルドで、ツールより先にこのステップが走って 9009 で落ちる。
            conf.AddPrivateDependency<ZenShaderBuildProject>(
                CommonTarget.GetWin64HostToolTargets()[0],
                DependencySetting.OnlyBuildOrder);

            string manifestPath = string.IsNullOrWhiteSpace(ManifestPath)
                ? @"[project.SourceRootPath]\Shaders.toml"
                : ManifestPath;
            string sourceRoot = string.IsNullOrWhiteSpace(ShaderSourceRoot)
                ? "[project.SourceRootPath]"
                : ShaderSourceRoot;
            string generatedDir = string.IsNullOrWhiteSpace(GeneratedDir)
                ? Path.Combine(Globals.IntermediateDirectory, @"Generated\Shaders")
                : GeneratedDir;
            string stampPath = Path.Combine(conf.IntermediatePath, "ZenShaderBuild.stamp");
            string shaderBuildExePath = Path.Combine(HostToolsTargetPath, "Zen-ShaderBuild.exe");
            const string CommandSeparator = " &amp;&amp; ";

            string buildCommand =
                Quote(shaderBuildExePath) +
                " build" +
                " --manifest " + Quote(manifestPath) +
                " --source-root " + Quote(sourceRoot) +
                " --generated-dir " + Quote(generatedDir) +
                " --target " + Quote(ShaderTarget) +
                " --stamp " + Quote(stampPath);

            string cleanCommand =
                Quote(shaderBuildExePath) +
                " clean" +
                " --manifest " + Quote(manifestPath) +
                " --generated-dir " + Quote(generatedDir) +
                " --target " + Quote(ShaderTarget) +
                " --stamp " + Quote(stampPath);

            conf.CustomProperties["DisableFastUpToDateCheck"] = "true";
            conf.CustomBuildSettings = new Configuration.NMakeBuildSettings
            {
                BuildCommand = buildCommand,
                RebuildCommand = cleanCommand + CommandSeparator + buildCommand,
                CleanCommand = cleanCommand,
                OutputFile = stampPath,
                AutoConfigure = false,
            };
        }

        [ConfigurePriority(ConfigurePriorities.Compiler + 100)]
        [Configure]
        public virtual void ConfigureShaderNMakeDisplay(Configuration conf, CommonTarget target)
        {
            if (conf.CustomBuildSettings == null)
            {
                return;
            }

            conf.Defines.Clear();
            conf.ExportDefines.Clear();
            conf.IncludePaths.Clear();
            conf.IncludePrivatePaths.Clear();
            conf.IncludeSystemPaths.Clear();
            conf.AdditionalCompilerOptions.Clear();
            conf.AdditionalLinkerOptions.Clear();
            conf.IntellisenseAdditionalDefines.Clear();
            conf.IntellisenseAdditionalCommandLineOptions.Clear();

            conf.CustomProperties["NMakePreprocessorDefinitions"] = "";
            conf.CustomProperties["NMakeIncludeSearchPath"] = "";
            conf.CustomProperties["AdditionalOptions"] = "";
        }

        private static string Quote(string value)
        {
            return "\"" + value + "\"";
        }
    }
}
