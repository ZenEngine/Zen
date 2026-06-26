using Sharpmake;
using System.IO;

namespace Zen
{
    public abstract class ZenShaderProject : CommonProject
    {
        private const Configuration.ProjectReferencesByPathContainer.RefOptions ProjectReferenceOnly = 0;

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
            conf.Output = Configuration.OutputType.Utility;
            conf.CustomTargetsFiles.Add(@"[project.SharpmakeCsPath]/VisualStudio/ZenShaderAssets.targets");
            conf.AddPrivateDependency<ZenShaderBuildProject>(
                target,
                DependencySetting.OnlyBuildOrder);
            conf.ProjectReferencesByPath.Add(
                Path.Combine(
                    Globals.IntermediateDirectory,
                    @"ProjectFiles\ShaderBuild\ShaderBuild_Win64.vcxproj"),
                refOptions: ProjectReferenceOnly);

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
            string shaderBuildExePath = Path.Combine("[conf.TargetPath]", "Zen-ShaderBuild.exe");

            conf.CustomProperties["ZenShaderBuildExe"] = shaderBuildExePath;
            conf.CustomProperties["ZenShaderManifestPath"] = manifestPath;
            conf.CustomProperties["ZenShaderGeneratedDir"] = generatedDir;
            conf.CustomProperties["ZenShaderTarget"] = ShaderTarget;
            conf.CustomProperties["ZenShaderBuildStamp"] = stampPath;

            // ZenShaderBuild owns incremental/cache decisions. Keep the MSBuild
            // project event always runnable so newly added convention-discovered
            // shader files are picked up without regenerating the project first.
            conf.EventPreBuildDescription = "ZenShaderBuild " + manifestPath;
            conf.EventPreBuild.Add(
                Quote(shaderBuildExePath)
                + " build"
                + " --manifest " + Quote(manifestPath)
                + " --source-root " + Quote(sourceRoot)
                + " --generated-dir " + Quote(generatedDir)
                + " --target " + Quote(ShaderTarget)
                + " --stamp " + Quote(stampPath));
        }

        private static string Quote(string value)
        {
            return "\"" + value + "\"";
        }
    }
}
