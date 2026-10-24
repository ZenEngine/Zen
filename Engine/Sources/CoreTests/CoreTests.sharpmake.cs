namespace Zen
{
    [Sharpmake.Generate]
    public class CoreTestsProject : CommonProject
    {
        public CoreTestsProject()
        {
            AddTargets(CommonTarget.GetDefaultTargets());
            Name = "CoreTests";
        }

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.SolutionFolder = "Tests";
            conf.Output = Configuration.OutputType.Exe;

            EnableSharedTestPch(conf);

            conf.AddPrivateDependency<CoreProject>(target);
            conf.AddPrivateDependency<FileSystemProject>(target);
            conf.AddPrivateDependency<GoogleTestProject>(target);
            conf.AddPrivateDependency<TestingProject>(target); // ZenTestPCH.h
            conf.Options.Add(Sharpmake.Options.Vc.Compiler.JumboBuild.Disable);
        }
    }
}
