using Sharpmake;

namespace Zen
{
    [Sharpmake.Generate]
    public class IoProject : CommonProject
    {
        public IoProject()
        {
            AddTargets(CommonTarget.GetDefaultTargets());
            Name = "Io";
        }

        protected override string ModuleApiName => "IO";

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.SolutionFolder = "Engine";

            conf.IncludePaths.Add(@"[project.SharpmakeCsPath]/Public");

            conf.AddPublicDependency<CoreProject>(target);
            conf.AddPrivateDependency<FileSystemProject>(target);
        }
    }
}
