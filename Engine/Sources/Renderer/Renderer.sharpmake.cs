
namespace Zen
{
    [Sharpmake.Generate]
    public class RendererProject : CommonProject
    {
        public RendererProject()
        {
            AddTargets(CommonTarget.GetDefaultTargets());
            Name = "Renderer";
        }

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.SolutionFolder = "Engine";
            conf.Output = Configuration.OutputType.Lib;

            conf.IncludePaths.Add(@"[project.SharpmakeCsPath]/Public");

            conf.AddPublicDependency<RenderCoreProject>(target);
        }
    }
}
