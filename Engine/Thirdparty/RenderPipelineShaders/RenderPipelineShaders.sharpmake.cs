using Sharpmake;
using System.IO;

namespace Zen
{
    [Sharpmake.Export]
    public class RenderPipelineShadersProject : CommonProject
    {
        public static readonly string RenderPipelineShadersRootPath = @"[project.SharpmakeCsPath]";

        public RenderPipelineShadersProject()
        {
            AddTargets(CommonTarget.GetDefaultTargets());
            Name = "RenderPipelineShaders";
        }

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.Output = Configuration.OutputType.None;
            conf.SolutionFolder = "Thirdparty";

            conf.IncludePaths.Add(Path.Combine(RenderPipelineShadersRootPath, "include"));

            if (target.Platform == Platform.win64)
            {
                string libDir = Path.Combine(RenderPipelineShadersRootPath, "build", "src", "Debug");

                conf.LibraryPaths.Add(libDir);
                conf.LibraryFiles.Add("rps_core.lib");
                conf.LibraryFiles.Add("rps_frontend.lib");
                conf.LibraryFiles.Add("rps_runtime.lib");
            }
        }
    }
}