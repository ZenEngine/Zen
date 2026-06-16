using Sharpmake;

namespace Zen
{
    [Sharpmake.Generate]
    public class RenderCoreTestsProject : CommonProject
    {
        public RenderCoreTestsProject()
        {
            AddTargets(CommonTarget.GetDefaultTargets());
            Name = "RenderCoreTests";
        }

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.SolutionFolder = "Tests";
            conf.Output = Configuration.OutputType.Exe;

            conf.AddPrivateDependency<RenderCoreProject>(target);
            conf.AddPrivateDependency<RhiProject>(target);
            conf.AddPrivateDependency<FileSystemProject>(target);
            conf.AddPrivateDependency<GoogleTestProject>(target);

            conf.Options.Add(Sharpmake.Options.Vc.Compiler.JumboBuild.Disable);
        }
    }
}
