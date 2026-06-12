
namespace Zen
{
    [Sharpmake.Generate]
    public class EngineProject : CommonProject
    {
        public EngineProject()
        {
            AddTargets(CommonTarget.GetDefaultTargets());
            Name = "Engine";
        }

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.SolutionFolder = "Engine";
            conf.Output = Configuration.OutputType.Lib;

            conf.IncludePaths.Add(@"[project.SharpmakeCsPath]/Public");

            conf.AddPublicDependency<RendererProject>(target);
        }
    }
}