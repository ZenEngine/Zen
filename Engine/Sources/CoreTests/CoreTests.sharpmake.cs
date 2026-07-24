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

            EnableSharedPch(conf);

            conf.AddPrivateDependency<CoreProject>(target);
            conf.AddPrivateDependency<FileSystemProject>(target);
            conf.AddPrivateDependency<GoogleTestProject>(target);
            conf.Options.Add(Sharpmake.Options.Vc.Compiler.JumboBuild.Disable);
        }
    }
}
