
namespace Zen
{
    [Sharpmake.Generate]
    public class AppCoreProject : CommonProject
    {
        public AppCoreProject()
        {
            AddTargets(CommonTarget.GetDefaultTargets());
            Name = "Core";
        }

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.SolutionFolder = "Engine";
            conf.Output = Configuration.OutputType.Lib;


            conf.AddPublicDependency<CoreProject>(target);
        }
    }
}