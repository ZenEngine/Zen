namespace Zen
{
    [Sharpmake.Generate]
    public class InputTestsProject : CommonProject
    {
        public InputTestsProject()
        {
            AddTargets(CommonTarget.GetDefaultTargets());
            Name = "InputTests";
        }

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.SolutionFolder = "Tests";
            conf.Output = Configuration.OutputType.Exe;

            conf.AddPrivateDependency<InputProject>(target);
            conf.AddPrivateDependency<AppCoreProject>(target);
            conf.AddPrivateDependency<CoreProject>(target);
            conf.AddPrivateDependency<GoogleTestProject>(target);
            conf.Options.Add(Sharpmake.Options.Vc.Compiler.JumboBuild.Disable);
        }
    }
}
