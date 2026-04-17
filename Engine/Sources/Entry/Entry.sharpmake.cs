
namespace Zen
{
    [Sharpmake.Generate]
    public class EntryProject : CommonProject
    {
        public EntryProject()
        {
            AddTargets(CommonTarget.GetDefaultTargets());
            Name = "Entry";
        }

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.SolutionFolder = "Engine";
            conf.Output = Configuration.OutputType.Exe;

            conf.AddPublicDependency<RhiProject>(target);
        }
    }
}