namespace Zen
{
    [Sharpmake.Generate]
    public class IoTestsProject : CommonProject
    {
        public IoTestsProject()
        {
            AddTargets(CommonTarget.GetDefaultTargets());
            Name = "IoTests";
        }

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.SolutionFolder = "Tests";
            conf.Output = Configuration.OutputType.Exe;

            conf.AddPrivateDependency<IoProject>(target);
            conf.AddPrivateDependency<FileSystemProject>(target);
            conf.AddPrivateDependency<GoogleTestProject>(target);
            conf.Options.Add(Sharpmake.Options.Vc.Compiler.JumboBuild.Disable);
        }
    }
}
