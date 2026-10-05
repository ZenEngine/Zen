using Sharpmake;

namespace Zen
{
    [Sharpmake.Generate]
    public class GroomCookTestsProject : CommonProject
    {
        public GroomCookTestsProject()
        {
            AddTargets(CommonTarget.GetDefaultTargets());
            Name = "GroomCookTests";
        }

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.SolutionFolder = "Tests";
            conf.Output = Configuration.OutputType.Exe;

            conf.AddPrivateDependency<GroomCookProject>(target);
            conf.AddPrivateDependency<EngineProject>(target); // ResGroom(cook → product → ロードの往復)
            conf.AddPrivateDependency<AssetProject>(target);
            conf.AddPrivateDependency<CoreProject>(target);
            conf.AddPrivateDependency<GoogleTestProject>(target);
            conf.Options.Add(Sharpmake.Options.Vc.Compiler.JumboBuild.Disable);
        }
    }
}
