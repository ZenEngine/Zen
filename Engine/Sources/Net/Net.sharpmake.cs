using Sharpmake;

namespace Zen
{
    [Sharpmake.Generate]
    public class NetProject : CommonProject
    {
        public NetProject()
        {
            AddTargets(CommonTarget.GetDefaultTargets());
            Name = "Net";
        }

        protected override string ModuleApiName => "NET";

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.SolutionFolder = "Engine";
            conf.IncludePaths.Add(@"[project.SharpmakeCsPath]/Public");

            conf.AddPublicDependency<CoreProject>(target);
        }

        public override void ConfigureWin64(Configuration conf, CommonTarget target)
        {
            base.ConfigureWin64(conf, target);
            conf.LibraryFiles.Add("ws2_32.lib");
        }
    }
}
