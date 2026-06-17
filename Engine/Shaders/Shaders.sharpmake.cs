using Sharpmake;
using System.IO;

namespace Zen
{
    [Sharpmake.Generate]
    public class ShadersProject : CommonProject
    {
        private const string ShaderFileExtension = ".slang";
        public ShadersProject()
        {
            // シェーダ(HLSL/slang)ビルド。NullRHI の Linux ビルドはシェーダを消費しないため含めない。
            AddTargets(CommonTarget.GetWin64Targets());
            Name = "Shaders";

            ExtensionBuildTools[ShaderFileExtension] = "ZSCTask";
            SourceFilesExtensions.Add(ShaderFileExtension);

            ShaderCompilerExePath = Globals.ShaderCompilerInstallPath;

            CustomTargetsFiles.Add("[project.SharpmakeCsPath]/VisualStudio/ZenShaderCompiler.targets");
            CustomPropsFiles.Add("[project.SharpmakeCsPath]/VisualStudio/ZenShaderCompiler.props");
        }

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.SolutionFolder = "Shaders";
            conf.Output = Configuration.OutputType.Utility;

            conf.TargetPath = Path.Combine(
                Globals.OutputDirectory,
                "[target.Platform]",
                "[target.Optimization]",
                "Shaders"
            );

            conf.SourceFilesBuildExcludeRegex.Add(@".*\.h\.slang$");
        }
    }
}
