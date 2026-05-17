
namespace Zen
{
    [Sharpmake.Generate]
    public class RenderCoreProject : CommonProject
    {
        public RenderCoreProject()
        {
            AddTargets(CommonTarget.GetDefaultTargets());
            Name = "RenderCore";
        }

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.SolutionFolder = "Engine";
            conf.Output = Configuration.OutputType.Lib;

            conf.IncludePaths.Add(@"[project.SharpmakeCsPath]/Public");

            conf.AddPublicDependency<RhiProject>(target);
            conf.AddPrivateDependency<RenderPipelineShadersProject>(target);
        }
    }
}