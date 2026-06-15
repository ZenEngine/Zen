using Sharpmake;

namespace Zen
{
    [Sharpmake.Export]
    public class RapidJsonProject : CommonProject
    {
        public RapidJsonProject()
        {
            AddTargets(CommonTarget.GetDefaultTargets());
            Name = "RapidJSON";
            SourceRootPath = @"[project.SharpmakeCsPath]";
        }

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.Output = Configuration.OutputType.None;
            conf.SolutionFolder = "Thirdparty";
            conf.IncludePaths.Add(@"[project.SharpmakeCsPath]/include");
        }
    }
}
