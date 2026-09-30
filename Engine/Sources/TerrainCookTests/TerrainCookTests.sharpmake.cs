using Sharpmake;

namespace Zen
{
    [Sharpmake.Generate]
    public class TerrainCookTestsProject : CommonProject
    {
        public TerrainCookTestsProject()
        {
            AddTargets(CommonTarget.GetDefaultTargets());
            Name = "TerrainCookTests";
        }

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.SolutionFolder = "Tests";
            conf.Output = Configuration.OutputType.Exe;

            conf.AddPrivateDependency<TerrainCookProject>(target);
            conf.AddPrivateDependency<ImageExrProject>(target);
            conf.AddPrivateDependency<ImageProject>(target);
            conf.AddPrivateDependency<AssetProject>(target);
            conf.AddPrivateDependency<CoreProject>(target);
            conf.AddPrivateDependency<FileSystemProject>(target);
            conf.AddPrivateDependency<GoogleTestProject>(target);
            conf.AddPrivateDependency<TestingProject>(target); // ZenTesting/TempDirectory.h
            conf.Options.Add(Sharpmake.Options.Vc.Compiler.JumboBuild.Disable);
        }
    }
}
