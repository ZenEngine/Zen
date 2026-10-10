using Sharpmake;

namespace Zen
{
    [Sharpmake.Generate]
    public class WorldPartitionTestsProject : CommonProject
    {
        public WorldPartitionTestsProject()
        {
            AddTargets(CommonTarget.GetDefaultTargets());
            Name = "WorldPartitionTests";
        }

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.SolutionFolder = "Tests";
            conf.Output = Configuration.OutputType.Exe;

            conf.AddPrivateDependency<WorldPartitionProject>(target);
            conf.AddPrivateDependency<WorldPartitionCookProject>(target); // cook の分割(cooked のレベル → セル)
            conf.AddPrivateDependency<EngineProject>(target);
            conf.AddPrivateDependency<AssetProject>(target); // セル単位の資産の試験が .znasset を書く(SaveAssetFile)
            conf.AddPrivateDependency<FileSystemProject>(target);
            conf.AddPrivateDependency<CoreProject>(target);
            conf.AddPrivateDependency<GoogleTestProject>(target);
            conf.Options.Add(Sharpmake.Options.Vc.Compiler.JumboBuild.Disable);
        }
    }
}
