using Sharpmake;

namespace Zen
{
    [Sharpmake.Generate]
    public class NavigationTestsProject : CommonProject
    {
        public NavigationTestsProject()
        {
            AddTargets(CommonTarget.GetDefaultTargets());
            Name = "NavigationTests";
        }

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.SolutionFolder = "Tests";
            conf.Output = Configuration.OutputType.Exe;

            conf.AddPrivateDependency<NavigationProject>(target);
            conf.AddPrivateDependency<NavigationIntegrationProject>(target); // World の衝突形状から作る(N2)
            conf.AddPrivateDependency<EngineProject>(target);
            conf.AddPrivateDependency<CoreProject>(target);
            conf.AddPrivateDependency<GoogleTestProject>(target);
            conf.Options.Add(Sharpmake.Options.Vc.Compiler.JumboBuild.Disable);
        }
    }
}
