
namespace Zen
{
    [Sharpmake.Generate]
    public class CoreProject : CommonProject
    {
        public CoreProject()
        {
            AddTargets(CommonTarget.GetDefaultTargets());
            Name = "Core";
        }

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.SolutionFolder = "Engine";
            conf.Output = Configuration.OutputType.Lib;

            conf.IncludePaths.Add(@"[project.SharpmakeCsPath]/Public");
        }
    }
}