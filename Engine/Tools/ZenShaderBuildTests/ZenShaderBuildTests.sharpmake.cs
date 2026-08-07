using Sharpmake;

namespace Zen
{
    [Sharpmake.Generate]
    public class ZenShaderBuildTestsProject : CommonProject
    {
        public ZenShaderBuildTestsProject()
        {
            AddTargets(CommonTarget.GetWin64HostToolTargets());
            Name = "ShaderBuildTests";
        }

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.SolutionFolder = "Tests";
            conf.Output = Configuration.OutputType.Exe;

            conf.AddPrivateDependency<ZenShaderBuildProject>(
                target,
                DependencySetting.OnlyBuildOrder);
            conf.AddPrivateDependency<GoogleTestProject>(target);
            conf.Options.Add(Sharpmake.Options.Vc.Compiler.JumboBuild.Disable);
        }
    }
}
