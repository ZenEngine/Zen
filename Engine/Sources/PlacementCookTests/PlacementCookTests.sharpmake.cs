using Sharpmake;

namespace Zen
{
    [Sharpmake.Generate]
    public class PlacementCookTestsProject : CommonProject
    {
        public PlacementCookTestsProject()
        {
            AddTargets(CommonTarget.GetDefaultTargets());
            Name = "PlacementCookTests";
        }

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.SolutionFolder = "Tests";
            conf.Output = Configuration.OutputType.Exe;

            conf.AddPrivateDependency<PlacementCookProject>(target);
            conf.AddPrivateDependency<AssetProject>(target);
            conf.AddPrivateDependency<CoreProject>(target);
            conf.AddPrivateDependency<FileSystemProject>(target);
            conf.AddPrivateDependency<GoogleTestProject>(target);
            conf.Options.Add(Sharpmake.Options.Vc.Compiler.JumboBuild.Disable);
        }
    }
}
