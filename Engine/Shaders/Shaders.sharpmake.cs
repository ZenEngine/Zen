using Sharpmake;

namespace Zen
{
    [Sharpmake.Generate]
    public class ShadersProject : CommonProject
    {
        private const string ShaderFileExtension = ".hlsl";
        public ShadersProject()
        {
            AddTargets(CommonTarget.GetDefaultTargets());
            Name = "Shaders";

            ExtensionBuildTools[ShaderFileExtension] = "DXCTask";
            SourceFilesExtensions.Add(ShaderFileExtension);

            CustomTargetsFiles.Add("[project.SharpmakeCsPath]/VisualStudio/dxc.targets");
            CustomPropsFiles.Add("[project.SharpmakeCsPath]/VisualStudio/dxc.props");
        }

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.SolutionFolder = "Shaders";
            conf.Output = Configuration.OutputType.Utility;
        }
    }
}