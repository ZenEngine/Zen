namespace Zen
{
    [Sharpmake.Generate]
    public class UiCoreTestsProject : CommonProject
    {
        public UiCoreTestsProject()
        {
            AddTargets(CommonTarget.GetDefaultTargets());
            Name = "UiCoreTests";
        }

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            EnableSharedTestPch(conf);

            conf.SolutionFolder = "Tests";
            conf.Output = Configuration.OutputType.Exe;

            conf.AddPrivateDependency<CoreProject>(target);
            conf.AddPrivateDependency<UiCoreProject>(target);
            conf.AddPrivateDependency<GoogleTestProject>(target);
            conf.AddPrivateDependency<TestingProject>(target); // ZenTestPCH.h
            conf.Options.Add(Sharpmake.Options.Vc.Compiler.JumboBuild.Disable);
        }
    }
}
