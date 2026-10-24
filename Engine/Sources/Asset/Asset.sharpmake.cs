namespace Zen
{
    [Sharpmake.Generate]
    public class AssetProject : CommonProject
    {
        public AssetProject()
        {
            AddTargets(CommonTarget.GetDefaultTargets());
            Name = "Asset";
        }

        protected override string ModuleApiName => "ASSET";

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.SolutionFolder = "Engine";
            conf.IncludePaths.Add(@"[project.SharpmakeCsPath]/Public");

            conf.AddPublicDependency<CoreProject>(target);
            conf.AddPublicDependency<FileSystemProject>(target);
            conf.AddPublicDependency<IoProject>(target);
            conf.AddPrivateDependency<XxHashProject>(target);
        }
    }
}
