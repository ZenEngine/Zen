namespace Zen
{
    [Sharpmake.Generate]
    public class ProjectProject : CommonProject
    {
        public ProjectProject()
        {
            AddTargets(CommonTarget.GetDefaultTargets());
            Name = "Project";
        }

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.SolutionFolder = "Project";
            conf.Output = Configuration.OutputType.Dll;

            conf.IncludePaths.Add(@"[project.SharpmakeCsPath]/Public");
            conf.Defines.Add("ZEN_DYNAMIC_MODULE=1");
            conf.AddPrivateDependency<EngineProject>(target);
        }
    }
}
