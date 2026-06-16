namespace Zen
{
    [Sharpmake.Generate]
    public class InputProject : CommonProject
    {
        public InputProject()
        {
            AddTargets(CommonTarget.GetDefaultTargets());
            Name = "Input";
        }

        protected override string ModuleApiName => "INPUT";

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.SolutionFolder = "Engine";
            conf.IncludePaths.Add(@"[project.SharpmakeCsPath]/Public");

            conf.AddPublicDependency<CoreProject>(target);
            conf.AddPublicDependency<AppCoreProject>(target);
        }
    }
}
