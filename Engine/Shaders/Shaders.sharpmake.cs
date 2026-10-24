using Sharpmake;
using System.IO;

namespace Zen
{
    [Sharpmake.Generate]
    public class ShaderAssetsProject : ZenShaderProject
    {
        public ShaderAssetsProject()
        {
            AddTargets(CommonTarget.GetWin64Targets());
            Name = "ShaderAssets";
            SourceRootPath = @"[project.SharpmakeCsPath]";
            ManifestPath = @"[project.SourceRootPath]\Shaders.toml";
            ShaderSourceRoot = "[project.SourceRootPath]";
            GeneratedDir = Path.Combine(Globals.IntermediateDirectory, @"Generated\Shaders");
            ShaderTarget = "windows-dx12";
        }

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.SolutionFolder = "Shaders";
            AddZenShaderBuildStep(conf, target);
        }
    }
}
