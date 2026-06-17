using Sharpmake;

namespace Zen
{
    [Sharpmake.Generate]
    public class RenderCoreTestsProject : CommonProject
    {
        public RenderCoreTestsProject()
        {
            AddTargets(CommonTarget.GetDefaultTargets());
            Name = "RenderCoreTests";
        }

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.SolutionFolder = "Tests";
            conf.Output = Configuration.OutputType.Exe;

            conf.AddPrivateDependency<RenderCoreProject>(target);
            conf.AddPrivateDependency<RhiProject>(target);
            conf.AddPrivateDependency<FileSystemProject>(target);
            conf.AddPrivateDependency<GoogleTestProject>(target);
            // JSON出力の検証は ZnJson の JsonDocument(RapidJSONを隠蔽)経由で行う。
            conf.AddPrivateDependency<JsonProject>(target);

            conf.Options.Add(Sharpmake.Options.Vc.Compiler.JumboBuild.Disable);
        }
    }
}
